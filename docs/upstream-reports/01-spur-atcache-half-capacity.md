# Upstream Bug Report: Spur `StackInterpreter` `atCache` Uses Only Half Its Capacity (4 of 8 Entries on Both 32-bit and 64-bit Spur)

- **Target repository:** `pharo-project/pharo-vm`
- **Component:** `VMMaker` (`StackInterpreter`)
- **Affected configurations:** All Spur `StackInterpreter` VMs (both **32-bit Spur** and **64-bit Spur**), and any `CoInterpreter` interpreter-fallback path executing `bytecodePrimAt` / `bytecodePrimAtPut`
- **Severity:** Performance defect (50% `atCache` capacity loss, elevated conflict-miss rate in `at:` / `at:put:` hot paths)

---

## Summary

In `StackInterpreter >> bytecodePrimAt` and `StackInterpreter >> bytecodePrimAtPut`, the receiver oop is indexed into `atCache` with:

```smalltalk
atIx := rcvr bitAnd: AtCacheMask.  "Index into atCache = 4N, for N = 0 ... 7"
```

where `AtCacheMask = 16r1C` (`0b11100`, selecting bits `2..4` to produce stride-4 offsets `0, 4, 8, 12, 16, 20, 24, 28` into the 8-entry cache).

In Spur, `SpurMemoryManager >> allocationUnit` is **8 bytes on both 32-bit and 64-bit Spur** (`"All objects are a multiple of 8 bytes in length"` — 32-bit Spur objects have an 8-byte header and are 8-byte aligned, unlike pre-Spur V3's 4-byte alignment). Consequently, every non-immediate heap oop has bits `0..2` equal to `0` (`(rcvr bitAnd: 7) = 0`).

Masking `rcvr` directly with `AtCacheMask = 16r1C` therefore always clears bit `2`, restricting `atIx` to only the 4 values **`0, 8, 16, 24`**. Slots `4, 12, 20, 28` in the `at:` half (and `AtPutBase + {4, 12, 20, 28}` in the `at:put:` half) are **permanently unreachable**, halving the effective `atCache` capacity from 8 entries to 4 entries in both halves.

---

## Root Cause

- `smalltalksrc/VMMaker/SpurMemoryManager.class.st` (line 2639):
  ```smalltalk
  SpurMemoryManager >> allocationUnit [
      "All objects are a multiple of 8 bytes in length"
      ^8
  ]
  ```
- `smalltalksrc/VMMaker/StackInterpreter.class.st`:
  - `StackInterpreter >> bytecodePrimAt` (line 2815):
    ```smalltalk
    atIx := rcvr bitAnd: AtCacheMask.  "Index into atCache = 4N, for N = 0 ... 7"
    ```
  - `StackInterpreter >> bytecodePrimAtPut` (line 2866):
    ```smalltalk
    atIx := (rcvr bitAnd: AtCacheMask) + AtPutBase.  "Index into atPutCache"
    ```
- These are the only two `atIx` index-computation sites in `VMMaker` (`commonVariable:at:cacheIndex:`, `commonVariable:at:put:cacheIndex:`, and `install:inAtCache:at:string:` all receive `atIx` as an argument).
- In the generated C (`generated/32/vm/src/interp.c` and `generated/64/vm/src/interp.c`), Slang emits:
  ```c
  #define AtCacheMask 0x1C
  ...
  _atIx = _rcvr & AtCacheMask;
  ...
  _atIx = (_rcvr & AtCacheMask) + AtPutBase;
  ```
- Because every Spur non-immediate oop satisfies `(_rcvr & 0x7) == 0`, `(_rcvr & 0x1C) & 0x4` is identically `0` on both 32-bit and 64-bit Spur.
- Shifting right by `1` before masking with `AtCacheMask` maps the lowest varying oop bits (`3..5`, corresponding to multiples of the 8-byte `allocationUnit`) onto bits `2..4`, restoring all 8 stride-4 entries `{0, 4, 8, 12, 16, 20, 24, 28}`.

*(Note: shifting by `objectMemory shiftForWord - 2` would only fix 64-bit Spur and would leave 32-bit Spur broken because 32-bit Spur has `shiftForWord = 2` while `allocationUnit = 8`.)*

---

## Minimal Reproducer

Cycling `at:` across 7 inner arrays held in an outer `Array` accesses 8 distinct receivers in total (`arrs` itself for `arrs at: i`, plus the 7 inner arrays for `inner at: 1`). With only 4 reachable `atCache` slots, every iteration is guaranteed to suffer conflict misses; with all 8 slots reachable, up to 8 distinct receivers can fit without pigeonhole collisions:

```smalltalk
| arrs sum |
arrs := (1 to: 7) collect: [ :i | Array new: 4 withAll: i ].
[
    sum := 0.
    1 to: 500000 do: [ :k |
        1 to: 7 do: [ :i | sum := sum + ((arrs at: i) at: 1) ] ].
    sum
] timeToRun
```

---

## Proposed Patch

Centralize the index computation in a single inlined helper so `bytecodePrimAt` and `bytecodePrimAtPut` cannot diverge:

```smalltalk
{ #category : 'indexing primitive support' }
StackInterpreter >> atCacheIndexFor: rcvr [
	"Spur objects are 8-byte aligned (allocationUnit = 8) on both 32-bit and 64-bit,
	 so bit 2 of rcvr is always 0. Shift right by 1 so bits 3..5 map onto AtCacheMask (16r1C),
	 addressing all 8 stride-4 entries (0, 4, 8, 12, 16, 20, 24, 28)."
	<inline: true>
	self assert: objectMemory allocationUnit = 8.
	^(rcvr >> 1) bitAnd: AtCacheMask
]
```

And use it at both call sites in `StackInterpreter`:

```diff
--- a/smalltalksrc/VMMaker/StackInterpreter.class.st
+++ b/smalltalksrc/VMMaker/StackInterpreter.class.st
@@ -2812,7 +2812,7 @@ StackInterpreter >> bytecodePrimAt [
 	rcvr := self stackValue: 1.
 	((objectMemory isNonImmediate: rcvr)
 	 and: [objectMemory isIntegerObject: index]) ifTrue:
-		[atIx := rcvr bitAnd: AtCacheMask.  "Index into atCache = 4N, for N = 0 ... 7"
+		[atIx := self atCacheIndexFor: rcvr.  "Index into atCache = 4N, for N = 0 ... 7"
 		(atCache at: atIx+AtCacheOop) ~= rcvr ifTrue:
 			[lkupClassTag := objectMemory fetchClassTagOfNonImm: rcvr.
 			 messageSelector := self specialSelector: 16.
@@ -2863,7 +2863,7 @@ StackInterpreter >> bytecodePrimAtPut [
 		ifFalse: [ correctRcvr := objectMemory isNonImmediate: rcvr ].
 	(correctRcvr
 	 and: [objectMemory isIntegerObject: index]) ifTrue:
-		[atIx := (rcvr bitAnd: AtCacheMask) + AtPutBase.  "Index into atPutCache"
+		[atIx := (self atCacheIndexFor: rcvr) + AtPutBase.  "Index into atPutCache"
 		 (atCache at: atIx+AtCacheOop) ~= rcvr ifTrue:
 			[lkupClassTag := objectMemory fetchClassTagOfNonImm: rcvr.
 			 messageSelector := self specialSelector: 17.
```

`AtCacheMask`, `AtCacheSize`, `AtPutBase`, `flushAtCache`, `commonVariable:at:cacheIndex:`, `commonVariable:at:put:cacheIndex:`, and `install:inAtCache:at:string:` require no changes: `atIx` still ranges over `{0, 4, 8, 12, 16, 20, 24, 28}` (and `+ AtPutBase` for `at:put:`).
