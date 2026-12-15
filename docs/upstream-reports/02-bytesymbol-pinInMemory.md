# Upstream Bug Report: `ByteSymbol >> #pinInMemory` Breaks `primitiveFlushCacheBySelector` (Stale Dispatch Persisting Across GC in `CoInterpreter`/`Cogit`, and Until GC in `StackInterpreter`)

- **Target repository:** `pharo-project/pharo-vm`
- **Component:** `VMMaker` (`SpurMemoryManager`, `StackInterpreter`, `CoInterpreter`, `Cogit`)
- **Affected configurations:** All Spur VMs (`CoInterpreter` / Cogit JIT and `StackInterpreter`), verified on Pharo 15 `b117` (64-bit Linux x86-64)
- **Severity:** **Correctness bug — silent wrong method dispatch**
  - On **`CoInterpreter` / `Cogit`**: stale inline-cache dispatch **persists across `Smalltalk garbageCollect`** until a subsequent `flushCache` / unlink of that selector or method-zone compaction/reclamation.
  - On **`StackInterpreter`**: stale `methodCache` dispatch until the next full GC or colliding cache eviction.

---

## Summary

Pinning a selector `ByteSymbol` via `#mySelector pinInMemory` can clone the symbol into a pinned OldSpace segment and install a forwarding pointer `oldSym -> newSym` (by code inspection, `becomeForward:` on a selector symbol takes the same `becomeEffectFlagsFor:` path).

Because `SpurMemoryManager >> becomeEffectFlagsFor:` returns **`0`** for non-pointer, non-`CompiledMethod` objects (such as `ByteSymbol` and `WideSymbol`), `postBecomeAction: 0` performs **no** method-cache invalidation and **no** `CogMethod` selector/inline-cache updating.

Subsequently, when a method for `#mySelector` is added, overridden, or removed, Pharo invokes `newSym flushCache` (primitive 119, `primitiveFlushCacheBySelector`) using the *new* pinned oop `newSym`:

1. **`Cogit >> unlinkSendsOf:isMNUSelector:`** scans `CogMethod` headers checking `cogMethod selector = newSym`. Pre-pin `CogMethod` headers still hold `oldSym`, so the early-out flag `mustScanAndUnlink` remains `false` and **no inline sends are unlinked**. When a later `Smalltalk garbageCollect` updates `oldSym -> newSym` inside machine code, it leaves the send site **linked to the old/superclass method** until a subsequent `flushCache` / unlink of that selector or method-zone reclamation.
2. **`StackInterpreterPrimitives >> primitiveFlushCacheBySelector`** (and `CoInterpreterPrimitives`) compares `(methodCache at: probe + MethodCacheSelector) = newSym` without following forwarded selectors, leaving `(oldSym, classTag) -> oldMethod` in `methodCache`. Existing callers whose literal frame still holds `oldSym` hit the stale `methodCache` entry and execute the wrong method until the next full GC or cache eviction.

---

## Minimal Reproducers (Verified on Pharo 15 `b117`)

### Reproducer A — Standard `compile:` override (Stale dispatch persisting across GC on `CoInterpreter` / Cogit)

```smalltalk
| base sub obj caller r1 r2 r3 direct |
[
    base := (Object << #PinSymBugBase slots: #(); package: 'Unclassified') install.
    sub := (base << #PinSymBugSub slots: #(); package: 'Unclassified') install.
    base compile: 'pinBugSel ^ 1'.
    base compile: 'callPinBug: x ^ x pinBugSel'.
    obj := sub new.
    caller := base new.
    Smalltalk garbageCollect.

    "1. Warm up Cogit inline cache / methodCache: PinSymBugSub inherits base>>#pinBugSel (^ 1)"
    1 to: 50 do: [ :i | r1 := caller callPinBug: obj ].

    "2. Pin #pinBugSel -> Spur clones oldSym to pinned OldSpace segment & forwards oldSym -> newSym"
    #pinBugSel pinInMemory.

    "3. Override #pinBugSel in subclass -> invokes newSym flushCache (primitive 119)"
    sub compile: 'pinBugSel ^ 999'.

    "4. Call through already-compiled caller (literal frame & CogMethod send site still hold oldSym)"
    r2 := caller callPinBug: obj.

    "5. Force full GC and call again"
    Smalltalk garbageCollect.
    r3 := caller callPinBug: obj.
    direct := obj perform: #pinBugSel.
    { r1. r2. r3. direct }
] ensure: [
    sub ifNotNil: [ sub removeFromSystem ].
    base ifNotNil: [ base removeFromSystem ] ]
```

**Observed output on stock `CoInterpreter` / Cogit (Pharo 15 `b117`):**

```text
Expected: #(1 999 999 999)
Actual:   #(1 1 1 999)   <-- r2 = 1 AND r3 = 1 even after Smalltalk garbageCollect!
```

### Reproducer B — Direct `MethodDictionary >> at:put:` (Reproduces on BOTH `CoInterpreter` and `StackInterpreter`)

Installing a pre-compiled method via `sub methodDict at: (Symbol intern: 'pinBugSel') put: newM` avoids the many message sends performed during Opal compilation (which can otherwise overwrite the colliding `methodCache` slot in `StackInterpreter`):

```smalltalk
| base sub obj caller newM r1 r2 r3 direct |
[
    base := (Object << #PinSymBugBase slots: #(); package: 'Unclassified') install.
    sub := (base << #PinSymBugSub slots: #(); package: 'Unclassified') install.
    base compile: 'pinBugSel ^ 1'.
    base compile: 'callPinBug: x ^ x pinBugSel'.
    newM := sub compiler source: 'pinBugSel ^ 999'; compile.
    obj := sub new.
    caller := base new.
    Smalltalk garbageCollect.

    1 to: 50 do: [ :i | r1 := caller callPinBug: obj ].
    #pinBugSel pinInMemory.
    sub methodDict at: (Symbol intern: 'pinBugSel') put: newM.

    r2 := caller callPinBug: obj.
    Smalltalk garbageCollect.
    r3 := caller callPinBug: obj.
    direct := obj perform: (Symbol intern: 'pinBugSel').
    { r1. r2. r3. direct }
] ensure: [
    sub ifNotNil: [ sub removeFromSystem ].
    base ifNotNil: [ base removeFromSystem ] ]
```

**Observed output (Pharo 15 `b117`):**

| VM | `r1` (before override) | `r2` (after override + `flushCache`) | `r3` (after `Smalltalk garbageCollect`) | `perform:` |
|---|---:|---:|---:|---:|
| Expected | `1` | `999` | `999` | `999` |
| **Stock `CoInterpreter` / Cogit** | `1` | **`1` (BUG)** | **`1` (BUG, persists across GC)** | `999` |
| **Stock `StackInterpreter`** | `1` | **`1` (BUG)** | `999` | `999` |

---

## Root Cause (Code Walkthrough)

1. **`SpurMemoryManager >> pinObject:`** (`smalltalksrc/VMMaker/SpurMemoryManager.class.st:11087-11126`):
   - Unless `objOop` is in PermSpace, > 1 MB, already in a pinned segment, or no pinned segment exists yet, `pinObject:` clones `objOop` to `oldClone` in a pinned OldSpace segment, forwards `objOop -> oldClone`, and calls:
     ```smalltalk
     becomeEffectsFlags := self becomeEffectFlagsFor: objOop.
     ...
     coInterpreter postBecomeAction: becomeEffectsFlags.
     ```
2. **`SpurMemoryManager >> becomeEffectFlagsFor:`** (`smalltalksrc/VMMaker/SpurMemoryManager.class.st:2959-2975`):
   - Only returns non-zero flags for pointer objects (`BecamePointerObjectFlag`, `BecameActiveClassFlag`) and `CompiledMethod`s (`BecameCompiledMethodFlag`). For `ByteSymbol` (byte format) or `WideSymbol` (word format), it returns **`0`**.
3. **`StackInterpreter >> postBecomeAction:`** (`smalltalksrc/VMMaker/StackInterpreter.class.st:10675-10711`) and **`CoInterpreter >> postBecomeAction:`** (`smalltalksrc/VMMaker/CoInterpreter.class.st:3992-4003`):
   - When `theBecomeEffectsFlags = 0`, neither `methodCache` nor the Cogit method zone is touched.
   - Furthermore, `StackInterpreter >> followForwardedMethodsInMethodCache` (`StackInterpreter.class.st:6358-6368`) only follows `MethodCacheMethod`, never `MethodCacheSelector`.
4. **`StackInterpreterPrimitives >> primitiveFlushCacheBySelector`** (`StackInterpreterPrimitives.class.st:1435-1449`) and **`CoInterpreterPrimitives >> primitiveFlushCacheBySelector`** (`CoInterpreterPrimitives.class.st:127-146`):
   - Compares `(methodCache at: probe + MethodCacheSelector) = selector` directly without checking `isOopForwarded:`.
5. **`Cogit >> unlinkSendsOf:isMNUSelector:`** (`smalltalksrc/VMMaker/Cogit.class.st:11873-11925`):
   - Performs an early-out scan checking `cogMethod selector = selector` (line 11905) before scanning send sites. Because pre-pin `CogMethod` headers still contain `oldSym` while `selector` is `newSym`, `mustScanAndUnlink` stays `false` and the routine returns early at line 11912.
   - Note that `Cogit >> followForwardedMethods` (`smalltalksrc/VMMaker/Cogit.class.st:6217-6222`) *already* implements selector forwarding (`objectMemory isOopForwarded: cogMethod selector`), confirming the invariant is intended to hold — it is simply never triggered when a symbol is forwarded via `pinObject:` (or `becomeForward:`).

---

## Suggested Fix

Keep the fast path free of overhead for uFFI `ByteArray` / `ByteString` pinning by targeting **only symbols** (not all byte/word objects):

1. **In `SpurMemoryManager >> becomeEffectFlagsFor:` + `postBecomeAction:`** (covers both `pinInMemory` and `become:` on symbols):
   - Add a `BecameSelectorFlag` (or `BecameSymbolFlag`) set **only** when `objOop` is a symbol — e.g., comparing `self classIndexOf: objOop` against `self classIndexOf: (coInterpreter specialSelector: 0)` for `ByteSymbol` (plus `WideSymbol` if its class index is cached/checked), so pinning ordinary `ByteArray` / `ByteString` buffers for uFFI continues to return `0` with zero extra work.
   - In `StackInterpreter >> postBecomeAction:`, when `BecameSymbolFlag` is set, **void** any `methodCache` entry whose `MethodCacheSelector` is forwarded (voiding rather than updating in place is required because `methodCache` is hashed by the selector oop's address).
   - In `CoInterpreter >> postBecomeAction:`, when `BecameSymbolFlag` is set, invoke `followForwardedMethodsInMethodZone` (which already updates `cogMethod selector` in `Cogit >> followForwardedMethods` and frees affected PICs) and follow forwarded selector literals in CogMethods.
2. **Defense-in-depth in `primitiveFlushCacheBySelector`** (`StackInterpreterPrimitives` & `CoInterpreterPrimitives`):
   - Normalize `selector` if it is itself forwarded, and when scanning `methodCache`, clear any entry whose `MethodCacheSelector` is forwarded and follows to `selector` (or matches `selector`).
   - In `Cogit >> unlinkSendsOf:isMNUSelector:`, if `cogMethod selector` is forwarded, compare its followed target against `selector` (and update `cogMethod selector`) so `mustScanAndUnlink` never falsely early-outs.

---

## Practical Exposure

This bug is latent unless a selector `Symbol` gets pinned in memory (for example, by code that passes a `Symbol` directly to an FFI buffer-pinning helper) and methods implementing that selector are subsequently added, overridden, or removed. Note that in addition to silent stale dispatch across GC, pinning a selector with a live `ClosedPIC` or `WideSymbol` can also abort `CoInterpreter` during a subsequent `fullGC` (`freeUnmarkedMachineCode -> unlinkSendsToFree -> error("could not find selector in method when unlinking send site")`).

---

## Verified Local Patch (Not Submitted Upstream)

Implemented and verified locally on `pharo-12`:

1. **`VMSpurObjectRepresentationConstants` & `SpurMemoryManager class >> initializeSpurObjectRepresentationConstants`**:
   - Added `BecameSymbolFlag := 32`.
2. **`SpurMemoryManager >> isSymbolObjectNonImm:`, `classAtIndex:sharesSuperclassWithClassAtIndex:`, & `becomeEffectFlagsFor:`**:
   - Returns `BecameSymbolFlag` strictly for `ByteSymbol` (matched via `classIndexOf:` against `splObj: SelectorDoesNotUnderstand`) and `WideSymbol` (32-bit word object whose class shares `ByteSymbol`'s superclass `Symbol`).
   - Continues to return **`0`** for `ByteArray`, `ByteString`, `Bitmap`, `BoxedFloat64`, `Float32Array`, `WordArray`, `WideString`, `LargeInteger`, and `ExternalAddress`, keeping uFFI buffer pinning strictly zero-overhead.
3. **`SpurMemoryManager >> pinObject:`, `become:with:twoWay:copyHash:`, `followSpecialSelectors`, `moveAllToPermSpace:`, `moveToPermSpaceInBulk:`, and `SpurSelectiveCompactor >> postCompactionAction`**:
   - Calls `coInterpreter preBecomeAction` in `pinObject:` when `becomeEffectsFlags ~= 0` so `CoInterpreter` enters `GCModeBecome` and runs `CogMethodZone >> followForwardedLiteralsInMegamorphicICList`.
   - Calls `followSpecialSelectors` whenever `BecameSymbolFlag` is set (and in `postCompactionAction`).
   - Includes `BecameSymbolFlag` in bulk perm-space and selective-compactor `becomeEffectsFlags`.
4. **`StackInterpreter >> postBecomeAction:`**:
   - Calls `flushMethodCache` whenever `BecameSymbolFlag` is set (covering both forwarded selectors from `pinObject:`/`becomeForward:` and two-way in-place equal-size `Symbol` swaps, while leaving pointer-object `become:` untouched).
   - Invokes `followForwardedMethodsInMethodZone` (`Cogit >> followForwardedMethods`) whenever `BecameCompiledMethodFlag + BecameSymbolFlag` is set.
5. **Defense-in-depth in `StackInterpreterPrimitives >> primitiveFlushCacheBySelector`, `CoInterpreterPrimitives >> primitiveFlushCacheBySelector`, and `Cogit >> unlinkSendsOf:isMNUSelector:`**:
   - Normalizes a forwarded `selector` once at entry (O(1), adding zero heap dereferences to the hot `recompileAll` / `methodCache` loops).

### Verification Matrix

| Target | Reproducer A (`compile:`) | Reproducer B (`at:put:`) | `WideSymbol` | `ClosedPIC` | `ByteArray` pin |
|---|---:|---:|---:|---:|---:|
| Unpatched `CoInterpreter` / Cogit (control) | BUG (`#(1 1 1 999)`) | BUG (`#(1 1 1 999)`) | VM abort in `fullGC` | VM abort in `fullGC` | `#(true 42 42)` |
| **Patched `CoInterpreter` / Cogit** | `#(1 999 999 999)` | `#(1 999 999 999)` | `#(1 999 999 999)` | `#(1 999 999)` | `#(true 42 42)` |
| **Patched Stock `StackInterpreter`** | `#(1 999 999 999)` | `#(1 999 999 999)` | `#(1 999 999 999)` | `#(1 999 999)` | `#(true 42 42)` |
| **Patched Native LLVM-IR JIT+AOT StackVM** | `#(1 999 999 999)` | `#(1 999 999 999)` | `#(1 999 999 999)` | `#(1 999 999)` | `#(true 42 42)` |
| **Patched WebAssembly (LLVM-IR + AOT + SIMD128)** | `#(1 999 999 999)` | `#(1 999 999 999)` | `#(1 999 999 999)` | `#(1 999 999)` | `#(true 42 42)` |

- **VMMaker Simulator SUnit**: `VMPinnedObjectTest` (including 8 new tests covering `ByteArray`/`ByteString`/`Bitmap`/`BoxedFloat64`/`WordArray`/`Float32Array` = `0`, `ByteSymbol`/`WideSymbol` = `BecameSymbolFlag`, and `methodCache`/`SpecialSelectors` flushing), `VMPinnedSymbolCogitTest` (2 new Cogit tests across all 5 ISAs: `X64`, `aarch64`, `IA32`, `ARMv5`, `riscv64`), `VMLookUpTest`, and `VMClassIndexReuseTest`: **270/270 passed**.
- **LLVM-IR Runtime Stress Suite**: `src/llvmir/tools/stress_runtime.py`: **9/9 passed** (including `s8_bytesymbol_pin_and_mega_cache`).
