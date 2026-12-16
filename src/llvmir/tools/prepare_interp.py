#!/usr/bin/env python3
"""prepare_interp.py - Prepare generated StackInterpreter interp.c for LLVM-IR Pass 1.

Usage:
    prepare_interp.py INTERP.c OUT.c LLVMIR_SRC_DIR

Transforms generated Slang interp.c into interp_llvmir.c:
  1. Renames interpret() -> static interpretGeneric(hotEntry, hotArg) that executes
     one bytecode (including any extA/extB prefix) or finishes one slow send/return
     and returns to the LLVM-IR Pass 1 threaded interpreter.
  2. Enlarges methodCache to 4096 x 8-word (64-byte aligned) entries holding
     precomputed activation metadata (first-bytecode IP offset, numNilTemps, frameFlags)
     and enlarges atCache to 64 entries.
  3. Includes LLVMIR_SRC_DIR/runtime_bridge.inc (which provides the compile-time
     _Static_assert layout checks, cold C runtime helpers, and interpret() entry).
"""
import re
import sys


def fail(msg: str) -> None:
    raise SystemExit(f"prepare_interp.py: {msg}")


def rewrite_in(text: str, old: str, new: str, count: int, label: str) -> str:
    n = text.count(old)
    if n != count:
        fail(f"{label}: expected {count} occurrence(s), found {n}:\n{old[:240]}")
    return text.replace(old, new)


def redefine(text: str, name: str, old: str, new: str) -> str:
    matches = re.findall(rf"^#define {name} (.*)$", text, re.M)
    if matches != [old]:
        fail(f"expected #define {name} {old}, found {matches}")
    return re.sub(
        rf"^(#define {name} ).*$",
        lambda m: m.group(1) + new,
        text,
        flags=re.M,
    )


def hook_flush_method_cache(text: str, non_gc_hook: str, gc_hook: str) -> str:
    """Hook /* end flushMethodCache */ distinguishing GC-only flushes from code/cache invalidation.

    fullGC() and forgetFreedClassIndices() already zero GIV(methodCache)[1..MethodCacheSize]
    and GIV(atCache)[1..AtCacheTotalSize] and never mutate CompiledMethod bytecodes/headers,
    so they must NOT bump Pass 3 AOT's g_aot_epoch (while Pass 2 JIT still flushes its code
    cache via gc_hook because JIT embeds raw heap oops).
    """
    marker = "/* end flushMethodCache */"
    gc_fns = {"fullGC", "forgetFreedClassIndices"}
    gc_seen = {fn: 0 for fn in gc_fns}
    non_gc_count = 0
    fn_re = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\(", re.M)

    out_parts = []
    pos = 0
    while True:
        idx = text.find(marker, pos)
        if idx < 0:
            out_parts.append(text[pos:])
            break
        out_parts.append(text[pos:idx])
        # Find enclosing top-level C function definition immediately preceding idx
        fn_name = None
        for m in fn_re.finditer(text, 0, idx):
            fn_name = m.group(1)
        if fn_name in gc_fns:
            gc_seen[fn_name] += 1
            if gc_hook:
                out_parts.append(f"{gc_hook}\n\t{marker}")
            else:
                out_parts.append(marker)
        else:
            non_gc_count += 1
            out_parts.append(f"{non_gc_hook}\n\t{marker}")
        pos = idx + len(marker)

    for fn, cnt in gc_seen.items():
        if cnt != 1:
            fail(f"hook_flush_method_cache: expected 1 flushMethodCache in {fn}, found {cnt}")
    if non_gc_count < 1:
        fail("hook_flush_method_cache: expected at least 1 non-GC flushMethodCache site")
    return "".join(out_parts)


def main() -> None:
    jit_mode = False
    aot_mode = False
    argv = list(sys.argv[1:])
    if "--jit" in argv:
        jit_mode = True
        argv.remove("--jit")
    if "--aot" in argv:
        aot_mode = True
        argv.remove("--aot")
    if len(argv) != 3:
        raise SystemExit(__doc__)
    interp_path, out_path, bridge_dir = argv[0], argv[1], argv[2]
    src = open(interp_path, "r", encoding="utf-8").read()

    start_marker = "\nsqInt\ninterpret(void)\n{"
    if src.count(start_marker) != 1:
        fail(f"{interp_path} has {src.count(start_marker)} interpret() definitions")
    s = src.index(start_marker) + 1
    e = src.index("\n}\n", s) + 3
    head, body, tail = src[:s], src[s:e], src[e:]

    # 1. Transform interpret() -> static interpretGeneric(hotEntry, hotArg)
    body = rewrite_in(
        body,
        "sqInt\ninterpret(void)\n{",
        "static __attribute__((noinline)) sqInt\ninterpretGeneric(sqInt hotEntry, sqInt hotArg)\n{",
        1,
        "interpret signature",
    )

    fetch_loop = (
        "\tcurrentBytecode = byteAtPointer(++local_instructionPointer);\n"
        "\t/* end fetchByte */\n"
        "\t/* end fetchNextBytecode */\n"
        "\twhile (1) {"
    )
    generic_entry = (
        "\tcurrentBytecode = byteAtPointer(local_instructionPointer);\n"
        "\tif (hotEntry == LLVMIR_HE_SEND) { lkupClassTag = hotArg; goto commonSendOrdinary; }\n"
        "\tif (hotEntry == LLVMIR_HE_EXECUTE) goto llvmirExecuteNewMethod;\n"
        "\tif (hotEntry == LLVMIR_HE_ACTIVATE) goto llvmirActivateNewMethod;\n"
        "\tif (hotEntry == LLVMIR_HE_RETURN) { localReturnValue = hotArg; goto commonReturn; }\n"
        "\tif (hotEntry == LLVMIR_HE_CALLERRETURN) { localReturnValue = hotArg; goto commonCallerReturn; }\n"
        "\twhile (1) {\n"
        "\t\tllvmirGenericExt:"
    )
    body = rewrite_in(body, fetch_loop, generic_entry, 1, "interpret entry loop")

    # extA (224) and extB (225) must loop back inside interpretGeneric to run the extended bytecode
    for lab, nxt in (("extABytecode", "case 225:"), ("extBBytecode", "case 226:")):
        if body.count(f"VM_LABEL({lab})") != 1:
            fail(f"expected 1 VM_LABEL({lab}), found {body.count(f'VM_LABEL({lab})')}")
        i = body.index(f"VM_LABEL({lab})")
        j = body.find("\t\t\tbreak;\n\t\t\t" + nxt, i)
        if j < 0:
            fail(f"{lab} does not end immediately before {nxt}")
        body = (
            body[:j]
            + "\t\t\tgoto llvmirGenericExt;\n\t\t\t"
            + nxt
            + body[j + len("\t\t\tbreak;\n\t\t\t" + nxt):]
        )

    # Labels inside commonSendOrdinary for HE_EXECUTE and HE_ACTIVATE
    if body.count("VM_LABEL(commonSendOrdinary)") != 1:
        fail("expected 1 VM_LABEL(commonSendOrdinary)")
    k = body.index("VM_LABEL(commonSendOrdinary)")
    end_find = "\t/* end findNewMethodInClassTag:ifFound: */\n"
    i = body.find(end_find, k)
    if i < 0:
        fail("commonSendOrdinary missing end findNewMethodInClassTag:ifFound:")
    i += len(end_find)
    body = body[:i] + "\t\t\t\t\t\t\t\tllvmirExecuteNewMethod:\n\t\t\t\t\t\t\t\t;\n" + body[i:]
    a = body.find("/* begin activateNewMethod */", i)
    if a < 0 or body.find("VM_LABEL(", i) < a:
        fail("commonSendOrdinary missing begin activateNewMethod")
    body = body[:a] + "llvmirActivateNewMethod:\n" + body[a:]

    # Return after executing one bytecode (or one extension sequence / slow send / return)
    loop_end = "\t\t\tbreak;\n\t\t}\n\t}\n\tlocal_instructionPointer -= 1;"
    loop_ret = (
        "\t\t\tbreak;\n\t\t}\n"
        "\t\tGIV(framePointer) = (char *)local_framePointer;\n"
        "\t\tGIV(instructionPointer) = (char *)local_instructionPointer;\n"
        "\t\tGIV(stackPointer) = (char *)local_stackPointer;\n"
        "\t\treturn 0;\n"
        "\t}\n"
        "\tlocal_instructionPointer -= 1;"
    )
    body = rewrite_in(body, loop_end, loop_ret, 1, "interpret loop end")

    # 2. Enlarge methodCache (4096 x 8 words, 64-byte aligned) and atCache (64 entries)
    n_mc = 4096
    head = redefine(head, "MethodCacheEntries", "0x400", hex(n_mc))
    head = redefine(head, "MethodCacheEntrySize", "4", "8")
    head = redefine(head, "MethodCacheMask", "0xFFC", hex((n_mc - 1) * 8))
    head = redefine(head, "MethodCacheSize", "4096", str(n_mc * 8))
    head = rewrite_in(
        head,
        "_iss sqIntptr_t methodCache[",
        "__attribute__((aligned(64))) _iss sqIntptr_t methodCache[",
        1,
        "methodCache alignment",
    )

    n_ac = 64
    head = redefine(head, "AtCacheMask", "0x1C", hex((n_ac - 1) * 4))
    head = redefine(head, "AtPutBase", "32", str(n_ac * 4))
    head = redefine(head, "AtCacheTotalSize", "64", str(n_ac * 8))
    head = rewrite_in(
        head,
        "#define AtCacheFmt 3\n",
        "#define LLVMIR_ATIX(r) ((((usqInt)(r)) >> 1) & AtCacheMask)\n#define AtCacheFmt 3\n",
        1,
        "AtCache index macro",
    )
    body = rewrite_in(
        body,
        "(((usqInt) _rcvr ) >> 1) & AtCacheMask",
        "LLVMIR_ATIX(_rcvr)",
        2,
        "atCache index in interpretGeneric",
    )

    mc_hash_macro = (
        "#define MethodCacheSelector 1\n"
        "#define LLVMIR_MCHASH(s, t) ((uint32_t)(s) ^ ((uint32_t)(t) << 3))\n"
    )
    head = rewrite_in(head, "#define MethodCacheSelector 1\n", mc_hash_macro, 1, "MCHASH macro")

    # Rewrite methodCache hash sites in tail (addNewMethodToCache & lookup functions)
    tail = rewrite_in(
        tail,
        "GIV(messageSelector) ^ ((sqInt) (((usqInt) _classTag ) << 2) )",
        "LLVMIR_MCHASH(GIV(messageSelector), _classTag)",
        1,
        "addNewMethodToCache hash",
    )
    tail = rewrite_in(
        tail,
        "_selector ^ ((sqInt) (((usqInt) _classTag ) << 2) )",
        "LLVMIR_MCHASH(_selector, _classTag)",
        2,
        "lookupInMethodCache hash",
    )

    # Populate precomputed activation words in addNewMethodToCache
    i = tail.find("\naddNewMethodToCache(sqInt _classObj)\n{")
    if i < 0:
        fail("addNewMethodToCache not found after interpret()")
    j = tail.index("\n}\n", i)
    fn_txt = tail[i:j]
    old_store = "GIV(methodCache)[_probe + MethodCachePrimFunction] = ((sqIntptr_t) primitiveFunctionPointer );"
    if fn_txt.count(old_store) != 2:
        fail(f"addNewMethodToCache stores MethodCachePrimFunction {fn_txt.count(old_store)} times, expected 2")
    fn_txt = re.sub(
        r"\n(\t+)" + re.escape(old_store),
        lambda m: m.group(0) + "\n" + m.group(1) + "llvmirFillMethodCacheEntry(&GIV(methodCache)[_probe], GIV(newMethod));",
        fn_txt,
    )
    tail = tail[:i] + fn_txt + tail[j:]

    # Refill precomputed activation metadata after two-way become: or method header mutation.
    # Must run AFTER flushBecommedClassesInMethodCache so bulk become:/moveToPermSpace
    # setting both BecameCompiledMethodFlag and BecameActiveClassFlag never re-populates
    # fast-class caches from stale pre-become methodCache entries.
    tail = rewrite_in(
        tail,
        "/* end flushBecommedClassesInMethodCache */\n\t\t}",
        "/* end flushBecommedClassesInMethodCache */\n\t\t}\n\t\tif (_theBecomeEffectsFlags & BecameCompiledMethodFlag) {\n\t\t\tllvmirRefillMethodCache();\n\t\t}",
        1,
        "flushBecommedClassesInMethodCache post-refill",
    )
    prim_obj_at_put = "\nprimitiveObjectAtPut(void)\n{"
    if tail.count(prim_obj_at_put) != 1:
        fail(f"primitiveObjectAtPut found {tail.count(prim_obj_at_put)} times in tail")
    pi = tail.index(prim_obj_at_put)
    pj = tail.index("\n}\n", pi)
    if jit_mode and aot_mode:
        tail = (
            tail[:pj]
            + "\n\tif (_index == 1 && (llvmir_jit_maybe_seen((Oop)_thisReceiver) || llvmir_aot_is_seen_or_old((Oop)_thisReceiver))) llvmirRefillMethodCache();"
            + "\n\tllvmir_jit_flush_method_on_write(_thisReceiver);"
            + "\n\tllvmir_aot_flush_method(_thisReceiver);"
            + tail[pj:]
        )
    elif jit_mode:
        tail = (
            tail[:pj]
            + "\n\tif (_index == 1 && llvmir_jit_maybe_seen((Oop)_thisReceiver)) llvmirRefillMethodCache();"
            + "\n\tllvmir_jit_flush_method_on_write(_thisReceiver);"
            + tail[pj:]
        )
    elif aot_mode:
        tail = (
            tail[:pj]
            + "\n\tif (_index == 1 && llvmir_aot_is_seen_or_old((Oop)_thisReceiver)) llvmirRefillMethodCache();"
            + "\n\tllvmir_aot_flush_method(_thisReceiver);"
            + tail[pj:]
        )
    else:
        tail = tail[:pj] + "\n\tif (_index == 1) llvmirRefillMethodCache();" + tail[pj:]

    if jit_mode:
        # Hook all Spur64 GC, become:, and cache invalidation sites for Pass 2 JIT!
        # GC-only flushes (fullGC / forgetFreedClassIndices) flush JIT code without bumping AOT epoch,
        # and clear AOT's cached Symbol oop table (llvmir_aot_ksel) so relocated Symbols re-cache cleanly.
        gc_hook = "llvmir_jit_flush_all_gc(); llvmir_aot_clear_ksel();" if aot_mode else "llvmir_jit_flush_all_gc();"
        tail = hook_flush_method_cache(tail, "llvmir_jit_flush_all();", gc_hook)
        tail = rewrite_in(
            tail,
            "/* end flushMethodCacheFrom:to: */",
            "llvmir_jit_on_scavenge();\n\t\t/* end flushMethodCacheFrom:to: */",
            1,
            "JIT scavenge hook",
        )
        tail = rewrite_in(
            tail,
            "/* end flushMethodCacheForMethod: */",
            "llvmir_jit_flush_method(_oldMethod);\n\t/* end flushMethodCacheForMethod: */",
            1,
            "JIT flushMethodCacheForMethod hook",
        )
        sel_fn = "\nprimitiveFlushCacheBySelector(void)\n{"
        if tail.count(sel_fn) != 1:
            fail("primitiveFlushCacheBySelector not found")
        si = tail.index(sel_fn)
        sj = tail.index("\n}\n", si)
        tail = tail[:sj] + "\n\tllvmir_jit_flush_selector(_selector);" + tail[sj:]

        become_fn = "\npostBecomeAction(sqInt _theBecomeEffectsFlags)\n{"
        if tail.count(become_fn) != 1:
            fail("postBecomeAction not found")
        bi = tail.index(become_fn)
        bj = tail.index("\n}\n", bi)
        btxt = tail[bi:bj]
        btxt = rewrite_in(
            btxt,
            "if (_theBecomeEffectsFlags != 0) {",
            "llvmir_jit_flush_mega_cache();\n"
            + ("\tllvmir_aot_clear_ksel();\n" if aot_mode else "")
            + "\tif (_theBecomeEffectsFlags != 0) {\n\t\tllvmir_clean_closure_invalidate(1);\n\t\tllvmir_jit_flush_all();",
            1,
            "JIT postBecomeAction hook",
        )
        tail = tail[:bi] + btxt + tail[bj:]

        # Guard direct CompiledMethod bytecode patching via primitiveAtPut,
        # primitiveStringAtPut, AND inline bytecodePrimAtPut (case 113 in interpretGeneric)
        atput_fn = "\nprimitiveAtPut(void)\n{"
        if tail.count(atput_fn) != 1:
            fail("primitiveAtPut not found")
        ai = tail.index(atput_fn)
        aj = tail.index("\n}\n", ai)
        atxt = tail[ai:aj]
        atxt = rewrite_in(
            atxt,
            "/* end stObject:at:put: */\n\t}\n\tif (!GIV(primFailCode)) {",
            "/* end stObject:at:put: */\n\t}\n\tif (!GIV(primFailCode)) {\n\t\tif ((((usqInt)longAt(_rcvr) >> 24) & 31) >= 24) llvmir_jit_flush_method_on_write(_rcvr);",
            1,
            "JIT primitiveAtPut compiledMethod guard",
        )
        tail = tail[:ai] + atxt + tail[aj:]

        satput_fn = "\nprimitiveStringAtPut(void)\n{"
        if tail.count(satput_fn) != 1:
            fail("primitiveStringAtPut not found")
        sai = tail.index(satput_fn)
        saj = tail.index("\n}\n", sai)
        satxt = tail[sai:saj]
        satxt = rewrite_in(
            satxt,
            "if (!GIV(primFailCode)) {\n\t\t/* begin pop:thenPush: */",
            "if (!GIV(primFailCode)) {\n\t\tif ((((usqInt)longAt(_rcvr) >> 24) & 31) >= 24) llvmir_jit_flush_method_on_write(_rcvr);\n\t\t/* begin pop:thenPush: */",
            1,
            "JIT primitiveStringAtPut compiledMethod guard",
        )
        tail = tail[:sai] + satxt + tail[saj:]

        body = rewrite_in(
            body,
            "/* end commonVariable:at:put:cacheIndex: */\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t\tif (!GIV(primFailCode)) {",
            "/* end commonVariable:at:put:cacheIndex: */\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t\tif (!GIV(primFailCode)) {\n\t\t\t\t\t\t\t\tif ((((usqInt)longAt(_rcvr) >> 24) & 31) >= 24) llvmir_jit_flush_method_on_write(_rcvr);",
            1,
            "JIT bytecodePrimAtPut compiledMethod guard",
        )

        # Hook voidVMStateForSnapshotFlushingExternalPrimitivesIf (called by both
        # primitiveVoidVMState / Smalltalk vm voidCogVMState AND primitiveSnapshot)
        void_fn = "\nvoidVMStateForSnapshotFlushingExternalPrimitivesIf("
        if tail.count(void_fn) != 1:
            fail("voidVMStateForSnapshotFlushingExternalPrimitivesIf not found")
        vi = tail.index(void_fn)
        vj = tail.index("\n}\n", vi)
        vtxt = tail[vi:vj]
        vtxt = rewrite_in(
            vtxt,
            "_activeContext = divorceAllFrames();",
            "_activeContext = divorceAllFrames();\n\tllvmir_jit_flush_all();",
            1,
            "JIT voidVMStateForSnapshot hook",
        )
        tail = tail[:vi] + vtxt + tail[vj:]

        # Native Pass 2 JIT default 8 KB stack pages (matching --stackPageSize help text):
        # StackInterpreter adds (IFrameSlots + 64) * BytesPerWord (560 B) and rounds up to a
        # power of two, so 7168 yields exact 8192-byte pages (~90 frames/page, 320 KB total
        # for 40 pages; safe on both 8 MB main threads and 4x-sized worker pthreads).
        # In Pass 2 JIT, every Spur StackPage overflow exits via llvmir_thunk_overflow
        # (resetting native baseRsp / hardware RSB) into handleStackOverflow and re-enters
        # JIT via OSR; raising the default page from 2 KB to 8 KB cuts Opal OSRs by 96%
        # while honoring any explicit --stackPageSize override.
        spb_fn = "\nsetDesiredStackPageBytes("
        if tail.count(spb_fn) != 1:
            fail("setDesiredStackPageBytes not found")
        spi = tail.index(spb_fn)
        spj = tail.index("\n}\n", spi)
        sptxt = tail[spi:spj]
        sptxt = rewrite_in(
            sptxt,
            "GIV(desiredStackPageBytes) = _desiredBytes;",
            "GIV(desiredStackPageBytes) = (_desiredBytes == 0) ? 7168 : _desiredBytes;",
            1,
            "JIT default 8KB stackPageBytes hook",
        )
        tail = tail[:spi] + sptxt + tail[spj:]
    elif aot_mode:
        # Hook Spur64 become: / cache invalidation / CompiledCode bytecode writes for Pass 3 AOT
        # (when Pass 2 JIT is OFF, e.g. WebAssembly or Native Pass 1 + Pass 3 AOT).
        # GC-only flushes (fullGC / forgetFreedClassIndices) already zero methodCache & atCache
        # and never mutate CompiledMethod bytecodes, so they must NOT bump g_aot_epoch,
        # but must clear llvmir_aot_ksel so GC-relocated Symbol oops re-cache cleanly.
        tail = hook_flush_method_cache(tail, "llvmir_aot_invalidate_all();", "llvmir_aot_clear_ksel();")
        tail = rewrite_in(
            tail,
            "/* end flushMethodCacheForMethod: */",
            "llvmir_aot_flush_method(_oldMethod);\n\t/* end flushMethodCacheForMethod: */",
            1,
            "AOT flushMethodCacheForMethod hook",
        )
        sel_fn = "\nprimitiveFlushCacheBySelector(void)\n{"
        if tail.count(sel_fn) != 1:
            fail("primitiveFlushCacheBySelector not found")
        si = tail.index(sel_fn)
        sj = tail.index("\n}\n", si)
        tail = tail[:sj] + "\n\tllvmir_aot_flush_selector();" + tail[sj:]
        become_fn = "\npostBecomeAction(sqInt _theBecomeEffectsFlags)\n{"
        if tail.count(become_fn) != 1:
            fail("postBecomeAction not found")
        bi = tail.index(become_fn)
        bj = tail.index("\n}\n", bi)
        btxt = tail[bi:bj]
        btxt = rewrite_in(
            btxt,
            "if (_theBecomeEffectsFlags != 0) {",
            "llvmir_aot_clear_ksel();\n\tif (_theBecomeEffectsFlags != 0) {\n\t\tllvmir_clean_closure_invalidate(1);\n\t\tllvmir_aot_invalidate_all();",
            1,
            "AOT postBecomeAction hook",
        )
        tail = tail[:bi] + btxt + tail[bj:]

        atput_fn = "\nprimitiveAtPut(void)\n{"
        if tail.count(atput_fn) != 1:
            fail("primitiveAtPut not found")
        ai = tail.index(atput_fn)
        aj = tail.index("\n}\n", ai)
        atxt = tail[ai:aj]
        atxt = rewrite_in(
            atxt,
            "/* end stObject:at:put: */\n\t}\n\tif (!GIV(primFailCode)) {",
            "/* end stObject:at:put: */\n\t}\n\tif (!GIV(primFailCode)) {\n\t\tif ((((usqInt)longAt(_rcvr) >> 24) & 31) >= 24) llvmir_aot_flush_method(_rcvr);",
            1,
            "AOT primitiveAtPut compiledMethod guard",
        )
        tail = tail[:ai] + atxt + tail[aj:]

        satput_fn = "\nprimitiveStringAtPut(void)\n{"
        if tail.count(satput_fn) != 1:
            fail("primitiveStringAtPut not found")
        sai = tail.index(satput_fn)
        saj = tail.index("\n}\n", sai)
        satxt = tail[sai:saj]
        satxt = rewrite_in(
            satxt,
            "if (!GIV(primFailCode)) {\n\t\t/* begin pop:thenPush: */",
            "if (!GIV(primFailCode)) {\n\t\tif ((((usqInt)longAt(_rcvr) >> 24) & 31) >= 24) llvmir_aot_flush_method(_rcvr);\n\t\t/* begin pop:thenPush: */",
            1,
            "AOT primitiveStringAtPut compiledMethod guard",
        )
        tail = tail[:sai] + satxt + tail[saj:]

        body = rewrite_in(
            body,
            "/* end commonVariable:at:put:cacheIndex: */\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t\tif (!GIV(primFailCode)) {",
            "/* end commonVariable:at:put:cacheIndex: */\n\t\t\t\t\t\t\t}\n\t\t\t\t\t\t\tif (!GIV(primFailCode)) {\n\t\t\t\t\t\t\t\tif ((((usqInt)longAt(_rcvr) >> 24) & 31) >= 24) llvmir_aot_flush_method(_rcvr);",
            1,
            "AOT bytecodePrimAtPut compiledMethod guard",
        )

        void_fn = "\nvoidVMStateForSnapshotFlushingExternalPrimitivesIf("
        if tail.count(void_fn) != 1:
            fail("voidVMStateForSnapshotFlushingExternalPrimitivesIf not found")
        vi = tail.index(void_fn)
        vj = tail.index("\n}\n", vi)
        vtxt = tail[vi:vj]
        vtxt = rewrite_in(
            vtxt,
            "_activeContext = divorceAllFrames();",
            "_activeContext = divorceAllFrames();\n\tllvmir_aot_invalidate_all();",
            1,
            "AOT voidVMStateForSnapshot hook",
        )
        tail = tail[:vi] + vtxt + tail[vj:]
    else:
        # Pure Pass 1 (Native or WebAssembly): keep CleanBlockClosure classIndex cache Reflectivity-safe!
        tail = hook_flush_method_cache(tail, "llvmir_clean_closure_invalidate(0);", "")
        tail = rewrite_in(
            tail,
            "/* end flushMethodCacheForMethod: */",
            "llvmir_clean_closure_invalidate(0);\n\t/* end flushMethodCacheForMethod: */",
            1,
            "Pass1 flushMethodCacheForMethod hook",
        )
        sel_fn = "\nprimitiveFlushCacheBySelector(void)\n{"
        if tail.count(sel_fn) != 1:
            fail("primitiveFlushCacheBySelector not found")
        si = tail.index(sel_fn)
        sj = tail.index("\n}\n", si)
        tail = tail[:sj] + "\n\tllvmir_clean_closure_invalidate(0);" + tail[sj:]
        become_fn = "\npostBecomeAction(sqInt _theBecomeEffectsFlags)\n{"
        if tail.count(become_fn) != 1:
            fail("postBecomeAction not found")
        bi = tail.index(become_fn)
        bj = tail.index("\n}\n", bi)
        btxt = tail[bi:bj]
        btxt = rewrite_in(
            btxt,
            "if (_theBecomeEffectsFlags != 0) {",
            "if (_theBecomeEffectsFlags != 0) {\n\t\tllvmir_clean_closure_invalidate(1);",
            1,
            "Pass1 postBecomeAction hook",
        )
        tail = tail[:bi] + btxt + tail[bj:]
        void_fn = "\nvoidVMStateForSnapshotFlushingExternalPrimitivesIf("
        if tail.count(void_fn) != 1:
            fail("voidVMStateForSnapshotFlushingExternalPrimitivesIf not found")
        vi = tail.index(void_fn)
        vj = tail.index("\n}\n", vi)
        vtxt = tail[vi:vj]
        vtxt = rewrite_in(
            vtxt,
            "_activeContext = divorceAllFrames();",
            "_activeContext = divorceAllFrames();\n\tllvmir_clean_closure_invalidate(1);",
            1,
            "Pass1 voidVMStateForSnapshot hook",
        )
        tail = tail[:vi] + vtxt + tail[vj:]

    # Stage 3: Hook single-source auto-vectorized SIMD kernels into numbered
    # primitives (105, 156, 158) while keeping C function identities intact for
    # Pass 2 JIT PIC matching, and intercept MiscPrimitivePlugin / FloatArrayPlugin
    # named primitive resolution (without touching pluginExports/pluginPrimitives).
    # 3a. primitiveStringCompareWith (prim 158)
    scw_fn = "\nprimitiveStringCompareWith(void)\n{"
    if tail.count(scw_fn) != 1:
        fail("primitiveStringCompareWith not found")
    scw_i = tail.index(scw_fn)
    scw_j = tail.index("\n}\n", scw_i)
    scw_txt = tail[scw_i:scw_j]
    scw_old = (
        "\tif (_order == null) {\n"
        "\t\t/* begin rawCompare:length:with:length:accessBlock: */\n"
        "\t\t_min = ((_strLength1 < _strLength2) ? _strLength1 : _strLength2);\n"
        "\t\tfor (_i = 0; _i < _min; _i += 1) {\n"
        "\t\t\t{\n"
        "\t\t\t\t_c1 = byteAt((_string1 + BaseHeaderSize) + _i);\n"
        "\t\t\t}\n"
        "\t\t\t{\n"
        "\t\t\t\t_c2 = byteAt((_string2 + BaseHeaderSize) + _i);\n"
        "\t\t\t}\n"
        "\t\t\tif (!(_c1 == _c2)) {\n"
        "\t\t\t\t_result = _c1 - _c2;\n"
        "\t\t\t\tgoto l5;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\t_result = _strLength1 - _strLength2;\n"
        "\t\tl5:\n"
        "\t\t;\n"
        "\t\t/* end rawCompare:length:with:length:accessBlock: */\n"
        "\t} else {\n"
        "\t\t/* begin rawCompare:length:with:length:accessBlock: */\n"
        "\t\t_min2 = ((_strLength1 < _strLength2) ? _strLength1 : _strLength2);\n"
        "\t\tfor (_i2 = 0; _i2 < _min2; _i2 += 1) {\n"
        "\t\t\t{\n"
        "\t\t\t\t/* begin fetchByte:ofObject: */\n"
        "\t\t\t\t_c12 = byteAt((_order + BaseHeaderSize) + (byteAt((_string1 + BaseHeaderSize) + _i2)));\n"
        "\t\t\t\t/* end fetchByte:ofObject: */\n"
        "\t\t\t}\n"
        "\t\t\t{\n"
        "\t\t\t\t/* begin fetchByte:ofObject: */\n"
        "\t\t\t\t_c22 = byteAt((_order + BaseHeaderSize) + (byteAt((_string2 + BaseHeaderSize) + _i2)));\n"
        "\t\t\t\t/* end fetchByte:ofObject: */\n"
        "\t\t\t}\n"
        "\t\t\tif (!(_c12 == _c22)) {\n"
        "\t\t\t\t_result = _c12 - _c22;\n"
        "\t\t\t\tgoto l7;\n"
        "\t\t\t}\n"
        "\t\t}\n"
        "\t\t_result = _strLength1 - _strLength2;\n"
        "\t\tl7:\n"
        "\t\t;\n"
        "\t\t/* end rawCompare:length:with:length:accessBlock: */\n"
        "\t}"
    )
    scw_new = (
        "\t(void)_c1; (void)_c12; (void)_c2; (void)_c22; (void)_i; (void)_i2; (void)_min; (void)_min2;\n"
        "\t_result = (sqInt)llvmir_simd_compare_bytes_collated(\n"
        "\t\t(const uint8_t *)(uintptr_t)(_string1 + BaseHeaderSize), (int64_t)_strLength1,\n"
        "\t\t(const uint8_t *)(uintptr_t)(_string2 + BaseHeaderSize), (int64_t)_strLength2,\n"
        "\t\t(_order == null) ? (const uint8_t *)0 : (const uint8_t *)(uintptr_t)(_order + BaseHeaderSize));"
    )
    scw_txt = rewrite_in(scw_txt, scw_old, scw_new, 1, "SIMD primitiveStringCompareWith")
    tail = tail[:scw_i] + scw_txt + tail[scw_j:]

    # 3b. primitiveCompareBytes (prim 156)
    cb_fn = "\nprimitiveCompareBytes(void)\n{"
    if tail.count(cb_fn) != 1:
        fail("primitiveCompareBytes not found")
    cb_i = tail.index(cb_fn)
    cb_j = tail.index("\n}\n", cb_i)
    cb_txt = tail[cb_i:cb_j]
    cb_txt = rewrite_in(
        cb_txt,
        "_result = memcmp(firstIndexableField(_arg1), firstIndexableField(_arg2), _len1);",
        "#ifdef __EMSCRIPTEN__\n"
        "\t_result = !llvmir_simd_bytes_equal((const uint8_t *)firstIndexableField(_arg1), (const uint8_t *)firstIndexableField(_arg2), (int64_t)_len1);\n"
        "#else\n"
        "\t_result = memcmp(firstIndexableField(_arg1), firstIndexableField(_arg2), _len1);\n"
        "#endif",
        1,
        "SIMD primitiveCompareBytes",
    )
    tail = tail[:cb_i] + cb_txt + tail[cb_j:]

    # 3c. primitiveStringReplace (prim 105, pure-bits branch: disjoint OR repStart >= start)
    sr_fn = "\nprimitiveStringReplace(void)\n{"
    if tail.count(sr_fn) != 1:
        fail("primitiveStringReplace not found")
    sr_i = tail.index(sr_fn)
    sr_j = tail.index("\n}\n", sr_i)
    sr_txt = tail[sr_i:sr_j]
    sr_old = (
        "\t\t_srcDelta = _replStart - _start;\n"
        "\t\tif (_arrayFmt >= (firstShortFormat())) {\n"
        "\t\t\tif (_arrayFmt >= (firstByteFormat())) {\n"
        "\t\t\t\tfor (_i = _start - 1; _i < _stop; _i += 1) {\n"
        "\t\t\t\t\t/* begin storeByte:ofObject:withValue: */\n"
        "\t\t\t\t\tbyteAtput((_array + BaseHeaderSize) + _i, byteAt((_repl + BaseHeaderSize) + (_srcDelta + _i)));\n"
        "\t\t\t\t\t/* end storeByte:ofObject:withValue: */\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        " else {\n"
        "\t\t\t\tfor (_i = _start - 1; _i < _stop; _i += 1) {\n"
        "\t\t\t\t\t/* begin storeShort16:ofObject:withValue: */\n"
        "\t\t\t\t\tshortAtput((_array + BaseHeaderSize) + ((sqInt) (((usqInt) _i ) << 1) ), shortAt((_repl + BaseHeaderSize) + ((sqInt) (((usqInt) (_srcDelta + _i) ) << 1) )));\n"
        "\t\t\t\t\t/* end storeShort16:ofObject:withValue: */\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}\n"
        " else {\n"
        "\t\t\tif (_arrayFmt >= (firstLongFormat())) {\n"
        "\t\t\t\tfor (_i = _start - 1; _i < _stop; _i += 1) {\n"
        "\t\t\t\t\t/* begin storeLong32:ofObject:withValue: */\n"
        "\t\t\t\t\tuint32AtPointerput((_array + BaseHeaderSize) + ((sqInt) (((usqInt) _i ) << 2) ), long32At((_repl + BaseHeaderSize) + ((sqInt) (((usqInt) (_srcDelta + _i) ) << 2) )));\n"
        "\t\t\t\t\t/* end storeLong32:ofObject:withValue: */\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        " else {\n"
        "\t\t\t\tfor (_i = _start - 1; _i < _stop; _i += 1) {\n"
        "\t\t\t\t\t/* begin storeLong64:ofObject:withValue: */\n"
        "\t\t\t\t\tlong64Atput((_array + BaseHeaderSize) + ((sqInt) (((usqInt) _i ) << 3) ), long64At((_repl + BaseHeaderSize) + ((sqInt) (((usqInt) (_srcDelta + _i) ) << 3) )));\n"
        "\t\t\t\t\t/* end storeLong64:ofObject:withValue: */\n"
        "\t\t\t\t}\n"
        "\t\t\t}\n"
        "\t\t}"
    )
    sr_new = (
        "\t\tif (_array != _repl || _replStart >= _start) {\n"
        "\t\t\tsqInt _shift = (_arrayFmt >= (firstByteFormat())) ? 0\n"
        "\t\t\t\t: ((_arrayFmt >= (firstShortFormat())) ? 1\n"
        "\t\t\t\t: ((_arrayFmt >= (firstLongFormat())) ? 2 : 3));\n"
        "\t\t\tsqInt _nbytes = ((_stop - _start) + 1) << _shift;\n"
        "\t\t\tllvmir_simd_copy_bytes_fwd(\n"
        "\t\t\t\t(uint8_t *)(uintptr_t)((_array + BaseHeaderSize) + ((sqInt)(((usqInt)(_start - 1)) << _shift))),\n"
        "\t\t\t\t(const uint8_t *)(uintptr_t)((_repl + BaseHeaderSize) + ((sqInt)(((usqInt)(_replStart - 1)) << _shift))),\n"
        "\t\t\t\t(int64_t)_nbytes);\n"
        "\t\t} else {\n"
        + sr_old
        + "\n\t\t}"
    )
    sr_txt = rewrite_in(sr_txt, sr_old, sr_new, 1, "SIMD primitiveStringReplace")
    tail = tail[:sr_i] + sr_txt + tail[sr_j:]

    # 3d. Named primitive lookup interception (primitiveExternalCall & primitiveDoNamedPrimitiveWithArgs)
    ext_call_1 = "_addr = ioLoadExternalFunctionOfLengthFromModuleOfLengthAccessorDepthInto(_functionName + BaseHeaderSize, _functionLength, _moduleName + BaseHeaderSize, _moduleLength, &_accessorDepth);"
    ext_call_2 = "_addr = ioLoadExternalFunctionOfLengthFromModuleOfLengthAccessorDepthInto(_functionName + BaseHeaderSize, _functionLength, _moduleName + BaseHeaderSize, _moduleLength, &GIV(metaAccessorDepth));"
    simd_resolve_stmt = (
        "\n\t_addr = llvmir_simd_resolve_named_prim("
        "(const char *)(uintptr_t)(_moduleName + BaseHeaderSize), (int64_t)_moduleLength, "
        "(const char *)(uintptr_t)(_functionName + BaseHeaderSize), (int64_t)_functionLength, "
        "(void (*)(void))_addr);"
    )
    tail = rewrite_in(tail, ext_call_1, ext_call_1 + simd_resolve_stmt, 1, "SIMD primitiveExternalCall hook")
    tail = rewrite_in(tail, ext_call_2, ext_call_2 + simd_resolve_stmt, 1, "SIMD primitiveDoNamedPrimitiveWithArgs hook")

    # 4. Include runtime_bridge.inc immediately before interpretGeneric()
    bridge_inc = f'#include "{bridge_dir}/runtime_bridge.inc"\n'
    out_text = head + bridge_inc + body + tail

    try:
        prev = open(out_path, "r", encoding="utf-8").read()
    except OSError:
        prev = None
    if prev != out_text:
        open(out_path, "w", encoding="utf-8").write(out_text)


if __name__ == "__main__":
    main()
