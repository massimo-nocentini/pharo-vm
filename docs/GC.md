# GC: what old space keeps, gives back and grows by

This page describes the policy of this VM's Spur memory manager for the memory that global garbage collections free: what an explicit GC gives back to the OS, what a GC that the VM runs on its own keeps, and how the allocation primitives make room.
It is **GC option C with variant S2**, the policy the user chose in Phase 2 (2026-12-06), with the fixes of its reviews and decision D2 (2026-12-07).
The code is `SpurMemoryManager` and `SpurSegmentManager` in `smalltalksrc/VMMaker`; the tests are in `VMSpurOldSpaceGarbageCollectorTest` and `VMPrimitiveTest` of VMMakerTests.

## Why

pharo-12's policy (here **M**) gives back every empty segment beyond the headroom at every global GC.
A loop that allocates large objects then frees and maps the same memory again at each GC, and a primitive whose allocation fails falls into the image's `Behavior>>#handleFailingBasicNew:`, whose `Smalltalk garbageCollect` gives back the very space the loop is about to reuse.
80e5b567a (here **P**) kept the old space that the program had just used after every GC, explicit ones too: faster loops, but a burst of 480 MB stayed mapped after `Smalltalk garbageCollect` (548 MB of old space instead of 78 on Pharo 15).
Options A and B of the review changed only what an explicit GC gives back; option C separates the two kinds of GC, and was taken.

## The policy

**The explicit GC gives everything back, as M.**
`Smalltalk garbageCollect` (`primitiveFullGC`) and the GC of a snapshot give back to the OS every empty segment beyond the headroom: after a burst of 480 MB dropped and one explicit GC, Pharo 15 has 78 MB of old space (RSS 99 MB), as under M.
An explicit GC also ends the state of a loop of large allocations (below).

**The allocation primitives make room themselves.**
`primitiveNewWithArg`, `primitiveNew`, `primitiveNewMethod` (for objects too large for eden) and `basicNewTenured`/`basicNewTenured:` (primitives 596 and 597) no longer fail into the image's `handleFailingBasicNew:`.
`SpurMemoryManager>>#makeRoomInOldSpaceFor:`:

1. grows old space **without a global GC** while the heap stays within `heapGrowthToSizeGCRatio` (0.333, vm parameter 55) of its size at the last global GC **plus `growHeadroom`** (16 MB) (`growOldSpaceWithinGCRatioFor:`; decision D2: a ratio of 0 grows nothing there);
2. else runs the VM's own global GC, and grows old space if that GC freed no chunk large enough;
3. and fails only when old space cannot grow (`maxOldSpaceSize`, vm parameter 67, or the OS).

An object that eden could hold still fails at once into the scavenge its allocation scheduled.
An allocation that cannot be satisfied runs one global GC before `OutOfMemory`, the image's: the primitives run none of their own when old space cannot grow, when the object is larger than old space, or while at most one global GC ran since their last one found no room.

**A GC that the VM runs on its own keeps a bounded part of what it frees.**
It keeps mapped at most `max(growHeadroom, heapGrowthToSizeGCRatio x the space in use, 2 x the object whose allocation ran it)` of the space it reclaims (`reclaimedSpaceToKeep`, `bytesToKeepForAllocation`), so that a loop finds its space again without a new mapping.
**Variant S2**: an empty segment larger than what it may keep plus `growHeadroom` is given back whatever free space that leaves (as 8b2f2f3e7 did); a segment up to that size stays only while giving it back would leave less than `growHeadroom` free (`SpurSegmentManager>>#releaseEmptySegmentsLargerThan:keepingFree:largerOnesKeepingFree:`).
So a one-off `Array new: 30000000` (240 MB in a 256 MB segment), dropped, is gone at the next automatic GC (87 / 95 / 122 MB of old space on Pharo 12 / Pharo 15 / the batteries image, where M and P keep 338 / 346 / 374 MB).
Large empty segments are never given back into `lowSpaceThreshold`, and never the one that holds the object being allocated.

**Loops of large allocations.**
When a segment that S2 gave back has to be mapped again within one GC for an object larger than half of it, the VM marks a loop: its automatic GCs then keep large empty segments mapped until a GC finds, before marking, an empty segment that holds such an object (`hasEmptySegmentHolding:`), or an explicit GC ends the state.
Without it, a loop of 35 MB allocations ran 20 full GCs instead of 11 and took 1.49-1.77x M's time; with it 0.62-0.74x of the version without.

**Refused growth.**
When the OS or `maxOldSpaceSize` refuses a growth, the primitive gives back the empty segments it kept below `shrinkThreshold` beyond `growHeadroom` (never into `lowSpaceThreshold`), forgets the refusal and grows once more: on WebAssembly, whose old space is one window of address space, fragmentation no longer ends in `OutOfMemory` where M had room.
Writing vm parameter 67 forgets a refused growth only when it raises the limit; vm parameter 55 refuses a ratio that is negative, infinite, NaN or beyond the largest C float; `shrinkThreshold` (vm parameter 24) gates the give-back of large empty segments as before.

## Measured: M, P and C

Native Cog VM (WebAssembly StackVM in node where said), Pharo 12, Pharo 15 and the batteries image; paired rounds with real alternation of the order, decoy reruns of every cell above 1 %, cores with idle hyperthread siblings.

| | M (pharo-12) | P (80e5b567a) | C (option C, S2) |
|---|---|---|---|
| explicit GC after a dropped 480 MB burst, old space MB (P12 / P15 / batteries) | 70 / 78 / 105 | 540 / 548 / 575 | 70 / 78 / 105 |
| automatic GC after a dropped burst of small Arrays, old space MB (P12 / P15 / batteries) | 187 / 195 / 172 | 557 / 564 / 542 | 238 / 246 / 223 |
| one dropped 240 MB Array, old space MB after the next automatic GC | 338 / 346 / 374 | 338 / 346 / 374 | 87 / 95 / 122 |
| eager pipelines at 1e7 (bench-pipe, ns per element, P15: W1-interval / W1-array / W2) | 86.6 / 117.5 / 76.5 | 63.1 / 96.2 / 51.7 | 63.9 / 97.9 / 52.2 |
| heap loops at 1e6 (P12: 30 x `collect:` + `select:`), ns per element / global GCs | 113.1 / 29 | 80.0 / 15 | 80.2 / 15 |

- Every bench-pipe line at 1e6 and 1e7 on the three images is faster than M with the ratio + 16 MB growth (dd379a283): 0.57-0.84 of M's total time with every GC counted; at 1e7, 16-34 % faster than M and as fast as P.
- The 145-cell eager regression set (lazy.st's `scripts/eager-regression.st`) stays within 2 % of M and of P after the decoy reruns: geometric means of the paired medians C/M 1.0047 / 0.9821 / 1.0051, and with the final fixes C against the version before them 0.9999 / 1.0007 / 1.0009.
- WebAssembly: after a 240 MB burst and one explicit GC M = C (70 / 78 / 105 MB), P 305-340 MB until a second GC; eager set C/M 0.9944.

**The costs, accepted (decision D2).**
Old space and the peak RSS are one growth step (16 MB) higher during loops that allocate within the ratio (VmHWM 126 / 145 / 188 MB against 111 / 130 / 157 on P12 / P15 / batteries; 31 MB more once on the batteries image), the same after an explicit GC.
Loops of large allocations are still 9-12 % slower than M (one extra global GC per loop before S2 recognises it).
The automatic GC keeps up to a third of the live heap more than M until the next explicit GC.

## Related

- `docs/Zstd.md`, gate G-A's M5: a one-shot decompression whose 47 MB answer follows a global GC is cold under M and under option C alike (a global GC gives the space back); reading into one buffer avoids it.
- `docs/WebAssembly.md`, Memory: the window of old space, `maxOldSpaceSize` within it, and the C heap below old space.
