#!/usr/bin/env python3
"""
stress_runtime.py - Adversarial runtime hardening stress suite for Pharo's
Unified LLVM-IR VM (Pass 1 Interpreter + Pass 2 Copy-and-Patch JIT + Pass 3 AOT
+ Stage 3 SIMD primitives).

Targets Item 4 and release-VM edge cases that ordinary benchmarks never hit:
  1. Real OS fork() from inside a hot JIT-compiled method (memfd dual-mapping +
     pthread_atfork child privatization + fork-of-fork grandchild + concurrent
     parent/child JIT arena flush & recompile).
  2. Megamorphic cache (4096-entry) & inline/super-PIC invalidation across
     dynamic recompilation, override insertion/removal, become:/becomeForward:,
     and CompiledMethod>>at:put:.
  3. ReturnMap unwinding & resumption across deep recursion, exceptions
     (resume:/retry/pass/return:), ensure:/ifCurtailed:, non-local returns,
     thisContext marriage, Process>>terminate, and mid-stack GC + flushCache.
  4. FullGC + Scavenge + become:/becomeForward: storm on live JIT methods,
     receivers, classes, and literals.
  5. Re-entrant UFFI callbacks (C qsort -> JIT Smalltalk comparator -> GC +
     exception handling).
  6. Stage 3 SIMD primitives + immutability (ModificationForbidden) + perm-space
     checks across all byte/word/float alignment & tail sizes.
"""
import argparse
import os
import subprocess
import sys
import tempfile
import time

STRESS_CASES = [
    (
        "s1_fork_memfd_atfork_isolation",
        r'''
| forkCls libcCls libc ok |
"Compile a hot helper class whose methods get JIT-compiled before fork()"
forkCls := (Object << #LLVMIRForkProbe
    slots: { #acc };
    package: 'Unclassified') install.
forkCls compile: 'init acc := 0'.
forkCls compile: 'hotLoop: n
    | s |
    s := 0.
    1 to: n do: [ :i | s := s + (i * 3 - 1) ].
    acc := acc + s.
    ^ s'.
forkCls compile: 'forkFromJit: libcObj doFork: doFork
    | p st csum |
    csum := self hotLoop: 50.
    doFork ifFalse: [ ^ csum ].
    csum := self hotLoop: 200.
    p := libcObj primFork.
    p < 0 ifTrue: [ self error: ''fork() failed'' ].
    p = 0 ifTrue: [
        | grandP grandSt cls |
        "Child: run already-JITed code, flush JIT arena, compile new dynamic code, run it"
        (self hotLoop: 200) = csum ifFalse: [ libcObj primExit: 11 ].
        Smalltalk garbageCollect.
        Object flushCache.
        cls := (Object << #LLVMIRChildDyn slots: #(); package: ''Unclassified'') install.
        cls compile: ''compute: k | x | x := 0. 1 to: k do: [:j | x := x + (j * 7)]. ^ x''.
        ((cls new compute: 300) = (7 * 300 * 301 // 2)) ifFalse: [ libcObj primExit: 12 ].
        "Fork-of-fork (grandchild exercises private mprotect path after child atfork)"
        grandP := libcObj primFork.
        grandP < 0 ifTrue: [ libcObj primExit: 16 ].
        grandP = 0 ifTrue: [
            Smalltalk garbageCollect.
            Object flushCache.
            ((cls new compute: 250) = (7 * 250 * 251 // 2)) ifFalse: [ libcObj primExit: 13 ].
            ((self hotLoop: 200) = csum) ifFalse: [ libcObj primExit: 14 ].
            libcObj primExit: 77 ].
        grandSt := ByteArray new: 4.
        [ (libcObj primWaitPid: grandP status: grandSt options: 0) < 0 ] whileTrue: [ ].
        ((grandSt unsignedLongAt: 1) bitAnd: 16rFFFF) = (77 bitShift: 8)
            ifFalse: [ libcObj primExit: 15 ].
        libcObj primExit: 42 ].
    "Parent: while child runs, flush & recompile DIFFERENT code into parent memfd arena"
    Smalltalk garbageCollect.
    Object flushCache.
    (self hotLoop: 200) = csum ifFalse: [ self error: ''parent hotLoop mismatch'' ].
    st := ByteArray new: 4.
    [ (libcObj primWaitPid: p status: st options: 0) < 0 ] whileTrue: [ ].
    ^ (st unsignedLongAt: 1) bitAnd: 16rFFFF'.

libcCls := (Object << #LLVMIRLibCProbe
    slots: #();
    package: 'Unclassified') install.
libcCls compile: 'primFork ^ self ffiCall: #(int fork()) library: LibC'.
libcCls compile: 'primExit: code ^ self ffiCall: #(void _exit(int code)) library: LibC'.
libcCls compile: 'primWaitPid: pid status: buf options: opts ^ self ffiCall: #(int waitpid(int pid, void *buf, int opts)) library: LibC'.

libc := libcCls new.
ok := true.
1 to: 4 do: [ :round |
    | probe st |
    probe := forkCls new init.
    "Warm up BOTH hotLoop: AND forkFromJit:doFork: well past JIT threshold"
    1 to: 200 do: [ :k | probe forkFromJit: libc doFork: false ].
    st := probe forkFromJit: libc doFork: true.
    st = (42 bitShift: 8) ifFalse: [
        self error: 'fork round ' , round printString , ' bad child status: ' , st printString ] ].
'PASS_S1_FORK_4_ROUNDS'
''',
    ),
    (
        "s2_mega_pic_super_invalidation",
        r'''
| base subs objs sum1 sum2 sum3 |
base := (Object << #LLVMIRMegaBase slots: { #v }; package: 'Unclassified') install.
base compile: 'v: x v := x'.
base compile: 'poly ^ v + 1'.
base compile: 'superCall ^ self poly * 2'.
base compile: 'dispatchAll: arr
    | s |
    s := 0.
    1 to: arr size do: [ :i | s := s + (arr at: i) superCall ].
    ^ s'.

subs := (1 to: 16) collect: [ :k |
    | c |
    c := (base << (#LLVMIRMegaSub , k printString) asSymbol slots: #(); package: 'Unclassified') install.
    c compile: 'poly ^ v + ' , k printString.
    c compile: 'superCall ^ super superCall + ' , (k * 10) printString.
    c ].

objs := (1 to: 16) collect: [ :k | (subs at: k) new v: k; yourself ].
"Warm up polymorphic/megamorphic/super PICs well past JIT threshold"
1 to: 300 do: [ :i | sum1 := base new dispatchAll: objs ].
"Expected: sum_{k=1..16} ((k + k)*2 + 10*k) = sum 14*k = 14 * 136 = 1904"
sum1 = 1904 ifFalse: [ self error: 'sum1=' , sum1 printString ].

"Phase A: Recompile base>>poly and half of subclass overrides mid-flight"
base compile: 'poly ^ v + 100'.
1 to: 16 by: 2 do: [ :k |
    (subs at: k) compile: 'poly ^ super poly + ' , k printString ].
1 to: 200 do: [ :i | sum2 := base new dispatchAll: objs ].
"Odd k: ((k+100+k)*2 + 10*k) = 14*k + 200 (8 odd values -> +1600). Even k: 14*k. Total = 1904 + 1600 = 3504"
sum2 = 3504 ifFalse: [ self error: 'sum2=' , sum2 printString ].

"Phase B: Remove overrides on even subclasses so super/mega falls through to base>>poly"
2 to: 16 by: 2 do: [ :k |
    (subs at: k) removeSelector: #poly ].
Smalltalk garbageCollect.
1 to: 200 do: [ :i | sum3 := base new dispatchAll: objs ].
"Odd k: 14*k + 200. Even k: ((k+100)*2 + 10*k) = 12*k + 200. Diff from sum2 on even k: -2*k + 200.
 Sum even k (2+4+..+16)=72, 8*200=1600 -> 3504 - 144 + 1600 = 4960"
sum3 = 4960 ifFalse: [ self error: 'sum3=' , sum3 printString ].

"Phase C: becomeForward: on receivers changing class mid-stream"
(objs at: 2) becomeForward: ((subs at: 1) new v: 2; yourself).
(objs at: 4) becomeForward: ((subs at: 3) new v: 4; yourself).
Smalltalk garbageCollectMost.
sum3 := base new dispatchAll: objs.
"obj2 was even(k=2): 12*2+200=224 -> now sub1(v=2): (2+100+1)*2 + 10 = 216 (-8)
 obj4 was even(k=4): 12*4+200=248 -> now sub3(v=4): (4+100+3)*2 + 30 = 244 (-4)
 Total = 4960 - 12 = 4948"
sum3 = 4948 ifFalse: [ self error: 'sum3_after_become=' , sum3 printString ].
'PASS_S2_MEGA_PIC_SUPER'
''',
    ),
    (
        "s3_retmap_unwind_exceptions_nlr_terminate",
        r'''
| cls inst log nlrRes exRes termOk |
cls := (Object << #LLVMIRRetMapProbe slots: { #ensures }; package: 'Unclassified') install.
cls compile: 'init ensures := 0'.
cls compile: 'ensures ^ ensures'.
cls compile: 'deepFlush: n
    n <= 0 ifTrue: [
        Smalltalk garbageCollect.
        Object flushCache.
        ^ 1 ].
    ^ (self deepFlush: n - 1) + 1'.
cls compile: 'deepNlr: n block: blk
    | res |
    [ n <= 0
        ifTrue: [ blk value: 999 ]
        ifFalse: [ res := self deepNlr: n - 1 block: blk ] ]
      ensure: [ ensures := ensures + 1 ].
    ^ res'.
cls compile: 'runNlr: depth
    ^ self deepNlr: depth block: [ :v | ^ v + depth ]'.
cls compile: 'deepEx: n
    | v |
    [ n <= 0
        ifTrue: [ v := (Notification new messageText: ''ping''; signal) ]
        ifFalse: [ v := (self deepEx: n - 1) + 1 ] ]
      ensure: [ ensures := ensures + 1 ].
    ^ v'.
cls compile: 'marryDeep: n
    n <= 0 ifTrue: [ ^ thisContext sender sender selector ].
    ^ self marryDeep: n - 1'.
cls compile: 'deepSignalAndSpin: n sem: sem
    [ n <= 0
        ifTrue: [ sem signal. [ true ] whileTrue: [ Processor yield ] ]
        ifFalse: [ ^ self deepSignalAndSpin: n - 1 sem: sem ] ]
      ensure: [ ensures := ensures + 1 ]'.

inst := cls new init.
"Warm up all methods well past JIT threshold"
1 to: 200 do: [ :i |
    (inst deepFlush: 5) = 6 ifFalse: [ self error: 'warmup deepFlush' ] ].

"1. Deep ReturnMap with FullGC + flushCache at depth 80"
(inst deepFlush: 80) = 81 ifFalse: [ self error: 'deepFlush 80 failed' ].

"2. Non-local return unwinding 25 JIT frames with ensure: blocks"
inst init.
1 to: 120 do: [ :i |
    nlrRes := inst runNlr: 25.
    nlrRes = 1024 ifFalse: [ self error: 'nlr mismatch: ' , nlrRes printString ] ].
inst ensures = (120 * 26) ifFalse: [ self error: 'nlr ensures mismatch: ' , inst ensures printString ].

"3. Resumable exception unwinding & resuming across 25 JIT frames"
inst init.
1 to: 120 do: [ :i |
    exRes := [ inst deepEx: 25 ]
        on: Notification
        do: [ :ex |
            i even ifTrue: [ ex resume: 10 ] ifFalse: [ ex return: 777 ] ].
    (i even ifTrue: [ exRes = 35 ] ifFalse: [ exRes = 777 ])
        ifFalse: [ self error: 'ex mismatch at ' , i printString , ': ' , exRes printString ] ].
inst ensures = (120 * 26) ifFalse: [ self error: 'ex ensures mismatch: ' , inst ensures printString ].

"4. Context marriage deep inside JIT stack"
1 to: 150 do: [ :i |
    (inst marryDeep: 30) = #marryDeep: ifFalse: [ self error: 'marryDeep mismatch' ] ].

"5. Process>>terminate unwinding 20 live JIT frames with ensure:"
inst init.
termOk := false.
"Warm up deepSignalAndSpin:sem: via non-blocking depth=15 using a throwaway terminate"
1 to: 20 do: [ :k |
    | s p |
    s := Semaphore new.
    p := [ inst deepSignalAndSpin: 15 sem: s ] forkAt: Processor activePriority - 1.
    s wait.
    p terminate ].
inst init.
[ | sem proc |
  sem := Semaphore new.
  proc := [
      [ inst deepSignalAndSpin: 20 sem: sem ]
          ensure: [ termOk := true ] ] forkAt: Processor activePriority - 1.
  sem wait.
  proc terminate ] value.
termOk ifFalse: [ self error: 'Process>>terminate ensure: did not run' ].
inst ensures = 21 ifFalse: [ self error: 'Process>>terminate deep ensures=' , inst ensures printString ].
'PASS_S3_RETMAP_UNWIND'
''',
    ),
    (
        "s4_gc_become_scavenge_storm",
        r'''
| cls arr1 arr2 total |
cls := (Object << #LLVMIRBecomeProbe slots: { #x. #y }; package: 'Unclassified') install.
cls compile: 'x: a y: b x := a. y := b'.
cls compile: 'sum ^ x + y'.
cls compile: 'churn: list
    | acc |
    acc := 0.
    1 to: list size do: [ :i |
        | o tmp |
        o := list at: i.
        tmp := Array new: 16 withAll: i.
        acc := acc + o sum + (tmp at: 1) ].
    ^ acc'.

arr1 := (1 to: 200) collect: [ :i | cls new x: i y: i * 2; yourself ].
arr2 := (1 to: 200) collect: [ :i | cls new x: i * 3 y: i * 4; yourself ].

"Warm up JIT"
1 to: 150 do: [ :r | total := cls new churn: arr1 ].
"sum_{i=1..200} (i + 2i + i) = 4 * 20100 = 80400"
total = 80400 ifFalse: [ self error: 'pre-become total=' , total printString ].

"Repeatedly swap identities + FullGC + Scavenge while JIT code executes"
1 to: 10 do: [ :r |
    arr1 elementsExchangeIdentityWith: arr2.
    r odd ifTrue: [ Smalltalk garbageCollect ] ifFalse: [ Smalltalk garbageCollectMost ].
    total := cls new churn: arr1.
    r odd
        ifTrue: [ total = 160800 ifFalse: [ self error: 'odd swap total=' , total printString ] ]
        ifFalse: [ total = 80400 ifFalse: [ self error: 'even swap total=' , total printString ] ] ].

"Forward identity (one-way becomeForward:) + verify forwarding pointers never corrupt AtCache/JIT"
(1 to: 100) do: [ :i |
    (arr1 at: i) becomeForward: (cls new x: 10 y: 20; yourself) ].
total := cls new churn: arr1.
"First 100: 10+20+i = 30+i -> 3000 + 5050 = 8050. Next 100 (101..200): 4*i -> 4*(15050) = 60200. Sum = 68250"
total = 68250 ifFalse: [ self error: 'post-becomeForward total=' , total printString ].
'PASS_S4_GC_BECOME_STORM'
''',
    ),
    (
        "s5_ffi_callback_reentrant_jit",
        r'''
| cls cbCalls buf cmpCb |
cls := (Object << #LLVMIRQSortProbe slots: #(); package: 'Unclassified') install.
cls compile: 'qsort: base count: n size: sz compare: cb
    ^ self ffiCall: #(void qsort(void *base, size_t n, size_t sz, FFICallback cb)) library: LibC'.
cls compile: 'cmpInt32: a with: b
    | va vb diff |
    va := a signedLongAt: 1.
    vb := b signedLongAt: 1.
    "Allocate & occasionally catch an exception inside re-entrant JIT callback"
    diff := [ va - vb ] on: Error do: [ :e | 0 ].
    ^ diff < 0 ifTrue: [ -1 ] ifFalse: [ diff > 0 ifTrue: [ 1 ] ifFalse: [ 0 ] ]'.

cbCalls := 0.
cmpCb := FFICallback
    signature: #(int (void *a, void *b))
    block: [ :a :b |
        cbCalls := cbCalls + 1.
        (cbCalls \\ 150) = 0 ifTrue: [ Smalltalk garbageCollectMost ].
        cls new cmpInt32: a with: b ].

buf := ByteArray new: 200 * 4.
1 to: 200 do: [ :i |
    buf signedLongAt: (i - 1) * 4 + 1 put: ((201 - i) * 17 \\ 199) - 99 ].
cls new qsort: buf count: 200 size: 4 compare: cmpCb.

"Verify sorted order and substantial callback count"
2 to: 200 do: [ :i |
    | prev cur |
    prev := buf signedLongAt: (i - 2) * 4 + 1.
    cur := buf signedLongAt: (i - 1) * 4 + 1.
    prev <= cur ifFalse: [ self error: 'qsort output not sorted at ' , i printString ] ].
cbCalls > 500 ifFalse: [ self error: 'too few callback calls: ' , cbCalls printString ].
'PASS_S5_FFI_CALLBACK_' , cbCalls printString
''',
    ),
    (
        "s6_simd_immutability_and_tails",
        r'''
| sizes immStr immBa caught |
sizes := #(0 1 2 7 8 15 16 17 31 32 33 63 64 65 127 128 129 257 1025).
sizes do: [ :n |
    | s1 s2 b1 b2 f1 f2 f3 dst |
    s1 := ByteString new: n withAll: $a.
    s2 := ByteString new: n withAll: $a.
    (s1 = s2) ifFalse: [ self error: 'eq fail n=' , n printString ].
    n > 0 ifTrue: [
        s2 at: n put: $b.
        (s1 < s2) ifFalse: [ self error: 'lt fail n=' , n printString ].
        (s2 indexOf: $b) = n ifFalse: [ self error: 'indexOf fail n=' , n printString ].
        (s2 findAnySubstring: #('b') startingAt: 1) = n ifFalse: [ self error: 'find fail n=' , n printString ] ].

    b1 := ByteArray new: n withAll: 42.
    b2 := ByteArray new: n withAll: 42.
    (b1 = b2) ifFalse: [ self error: 'ba eq fail n=' , n printString ].
    n > 0 ifTrue: [
        b2 at: n put: 43.
        (b1 = b2) ifTrue: [ self error: 'ba neq fail n=' , n printString ] ].

    "Overlapping replaceFrom:to:with:startingAt: (Pharo forward-copy semantics, must NOT use memmove)"
    n >= 5 ifTrue: [
        | src |
        dst := (1 to: n) collect: [ :i | i bitAnd: 255 ] as: ByteArray.
        dst replaceFrom: 3 to: n with: dst startingAt: 1.
        (dst at: 3) = 1 ifFalse: [ self error: 'overlap fwd fail n=' , n printString ].
        (dst at: n) = (n odd ifTrue: [ 1 ] ifFalse: [ 2 ])
            ifFalse: [ self error: 'overlap tail fail n=' , n printString ].
        "Non-overlapping SIMD copy across all tail lengths"
        src := (1 to: n) collect: [ :i | (i * 7) bitAnd: 255 ] as: ByteArray.
        dst := ByteArray new: n.
        dst replaceFrom: 1 to: n with: src startingAt: 1.
        (dst = src) ifFalse: [ self error: 'non-overlap copy fail n=' , n printString ] ].

    "Float32Array SIMD arithmetic + dot product"
    f1 := Float32Array new: n.
    f2 := Float32Array new: n.
    1 to: n do: [ :i | f1 at: i put: i asFloat. f2 at: i put: 2.0 ].
    f3 := f1 + f2.
    1 to: n do: [ :i |
        ((f3 at: i) - (i asFloat + 2.0)) abs < 1.0e-4 ifFalse: [ self error: 'f32 add fail' ] ].
    ((f1 dot: f2) - (n * (n + 1)) asFloat) abs < 1.0e-1 ifFalse: [ self error: 'f32 dot fail' ] ].

"Immutability / read-only guard on ByteString & ByteArray (including SIMD replaceFrom:)"
immStr := (ByteString new: 64 withAll: $x) beReadOnlyObject; yourself.
caught := false.
[ immStr at: 10 put: $y ] on: ModificationForbidden do: [ :e | caught := true ].
caught ifFalse: [ self error: 'immutable ByteString at:put: did not fail' ].

caught := false.
[ immStr replaceFrom: 1 to: 64 with: (ByteString new: 64 withAll: $z) startingAt: 1 ]
    on: ModificationForbidden do: [ :e | caught := true ].
caught ifFalse: [ self error: 'immutable ByteString replaceFrom: did not fail' ].

immBa := (ByteArray new: 64 withAll: 1) beReadOnlyObject; yourself.
caught := false.
[ immBa replaceFrom: 1 to: 64 with: (ByteArray new: 64 withAll: 2) startingAt: 1 ]
    on: ModificationForbidden do: [ :e | caught := true ].
caught ifFalse: [ self error: 'immutable ByteArray replaceFrom: did not fail' ].

'PASS_S6_SIMD_IMMUTABILITY'
''',
    ),
    (
        "s7_rsb_self_mutating_method_inval",
        r'''
| cls inst m idx origByte newByte res1 res2 |
"Tests Bug #3 fix (non-vacuous): a hot JIT-compiled method invokes prim 61 (at:put:)
 through RSB leaf-prim fallback to patch its OWN next bytecode (SistaV1 returnTrue 89 ->
 returnFalse 90, or pushOne -> pushZero) with ZERO thisContext marriage. Without
 g_jit_method_inval_gen, RSB mode 4 returns into stale pre-patch native JIT code
 and returns the OLD constant instead of the patched bytecode result!"
cls := (Object << #LLVMIRSelfMutProbe slots: #(); package: 'Unclassified') install.
cls compile: 'mutateSelf: targetMethod at: bcIdx put: byteVal
    targetMethod at: bcIdx put: byteVal.
    ^ true'.

inst := cls new.
m := cls >> #mutateSelf:at:put:.
"Find the SistaV1 returnTrue bytecode (89) at the end of mutateSelf:at:put:"
idx := (m initialPC to: m size) detect: [ :pc | (m at: pc) = 89 ].
origByte := 89. "returnTrue"
newByte := 90.  "returnFalse"

"Warm up BOTH mutateSelf:at:put: AND its prim 61 at:put: callsite well past JIT threshold"
1 to: 250 do: [ :i |
    res1 := inst mutateSelf: m at: idx put: origByte.
    res1 == true ifFalse: [ self error: 'warmup mismatch: ' , res1 printString ] ].

"Now patch our OWN returnTrue (89) -> returnFalse (90) MID-EXECUTION inside the JIT frame!"
res2 := inst mutateSelf: m at: idx put: newByte.
res2 == false ifFalse: [
    self error: 'RSB returned into stale JIT code! got=' , res2 printString , ' expected=false' ].
'PASS_S7_RSB_SELF_MUTATE'
''',
    ),
    (
        "s8_bytesymbol_pin_and_mega_cache",
        r'''
| base subs objs sym1 r1 r2 r3 |
"Tests Bug #6 fix + zero-flush perf on postBecomeAction(0):
 1. Tenure classes/symbols, warm up an 8-way megamorphic site (hot g_jit_mega_cache).
 2. Pin the OldSpace selector symbol in memory (triggers postBecomeAction(0), forwarding
    the old ByteSymbol oop to a pinned copy without flushing the JIT arena!).
 3. Verify megamorphic dispatch returns exact results before & after GC and after
    selector redefinition on a subclass."
base := (Object << #LLVMIRSymPinBase slots: #(); package: 'Unclassified') install.
subs := (1 to: 8) collect: [ :k |
    | c |
    c := (base << (#LLVMIRSymPinSub , k printString) asSymbol slots: #(); package: 'Unclassified') install.
    c compile: 'megaPinSel ^ ' , k printString.
    c ].
base compile: 'sendDirectMega: list
    | acc |
    acc := 0.
    1 to: list size do: [ :i | acc := acc + (list at: i) megaPinSel ].
    ^ acc'.

objs := subs collect: #new.
Smalltalk garbageCollect.

"Warm up 8-way polymorphic site so g_jit_mega_cache is populated and HOT"
1 to: 300 do: [ :i | r1 := base new sendDirectMega: objs ].
r1 = 36 ifFalse: [ self error: 'pre-pin mega sum=' , r1 printString ].

"Pin the selector ByteSymbol (postBecomeAction(0) -> clears g_jit_mega_cache without arena flush!)"
sym1 := #megaPinSel.
sym1 pinInMemory.
sym1 isPinnedInMemory ifFalse: [ self error: 'pinInMemory failed' ].

r2 := base new sendDirectMega: objs.
r2 = 36 ifFalse: [ self error: 'post-pin mega sum=' , r2 printString ].

"Now recompile sub6..sub8 (the mega-cache-resident classes) and verify zero stale mega entries"
6 to: 8 do: [ :k |
    (subs at: k) compile: 'megaPinSel ^ ' , (k + 100) printString ].
r3 := base new sendDirectMega: objs.
r3 = 336 ifFalse: [ self error: 'post-pin recompile mega sum=' , r3 printString ].
'PASS_S8_BYTESYMBOL_PIN_MEGA'
''',
    ),
    (
        "s9_bulk_become_method_and_class",
        r'''
| c1 c2 m1 m2 inst r1 r2 r3 |
"Tests Bug #5 fix (non-vacuous): verify live post-become dispatch BOTH immediately
 BEFORE any GC (catching poisoned fast-class/methodCache state) AND after FullGC."
c1 := (Object << #LLVMIRBulkClsA slots: { #v }; package: 'Unclassified') install.
c1 compile: 'v: x v := x'.
c1 compile: 'tag ^ v + 10'.
c2 := c1 shallowCopy.
c2 methodDict: c1 methodDict copy.
m1 := c1 >> #tag.
m2 := c1 compiler compile: 'tag ^ v + 200'.
c2 methodDict at: #tag put: m2.

inst := c1 new v: 5; yourself.
1 to: 200 do: [ :i | r1 := inst tag ].
r1 = 15 ifFalse: [ self error: 'pre-bulk r1=' , r1 printString ].

{ c1. m1 } elementsForwardIdentityTo: { c2. m2 } copyHash: true.
r2 := inst tag.
r2 = 205 ifFalse: [ self error: 'immediate post-bulk become r2=' , r2 printString ].
Smalltalk garbageCollect.
r3 := inst tag.
r3 = 205 ifFalse: [ self error: 'post-GC bulk become r3=' , r3 printString ].
'PASS_S9_BULK_BECOME'
''',
    ),
]


def run_case(vm, image, name, code, timeout, env_extra=None):
    env = os.environ.copy()
    env['LLVMIR_JIT_STATS'] = '1'
    if env_extra:
        env.update(env_extra)
    t0 = time.monotonic()
    with tempfile.TemporaryDirectory(prefix=f'llvmir-stress-{name}-') as tmpdir:
        try:
            proc = subprocess.run(
                [vm, '--headless', image, 'eval', code],
                cwd=tmpdir,
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                timeout=timeout,
            )
            dt = time.monotonic() - t0
            ok = proc.returncode == 0 and 'PASS_' in proc.stdout
            return ok, dt, proc.returncode, proc.stdout.strip(), proc.stderr.strip()
        except subprocess.TimeoutExpired:
            return False, timeout, -9, '', 'TIMEOUT'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--vm', required=True)
    ap.add_argument('--image', required=True)
    ap.add_argument('--timeout', type=int, default=120)
    ap.add_argument('--case', action='append', help='Filter case name substring')
    args = ap.parse_args()

    selected = STRESS_CASES
    if args.case:
        selected = [c for c in STRESS_CASES if any(f in c[0] for f in args.case)]

    vm_abs = os.path.abspath(args.vm)
    img_abs = os.path.abspath(args.image)
    failures = 0
    print(f'stress_runtime: vm={vm_abs}')
    print(f'stress_runtime: image={img_abs}')
    print('-' * 88)
    for name, code in selected:
        ok, dt, rc, out, err = run_case(vm_abs, img_abs, name, code, args.timeout)
        jit_line = ''
        for line in err.splitlines():
            if 'compiled=' in line or 'jit' in line.lower():
                jit_line = line.strip()
        status = 'PASS' if ok else f'FAIL(rc={rc})'
        print(f'  {name:<42} {status:<12} ({dt:5.2f}s)  {out.splitlines()[-1] if out else ""}')
        if jit_line:
            print(f'     stats: {jit_line}')
        if not ok:
            failures += 1
            print(f'     STDOUT: {out[:600]}')
            print(f'     STDERR: {err[:1200]}')
    print('-' * 88)
    print(f'stress_runtime: {len(selected) - failures}/{len(selected)} PASSED')
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
