# UtilsPlugin

The UtilsPlugin gives the image five small numerical and textual features, written in C:

- the **fused multiply-add** of Floats, `x * y + z` with one rounding (C's `fma`);
- the **splitting of strings** between delimiter characters (as `strtok_r`, and with empty fields);
- the **points of Bézier curves**, by a de Casteljau scheme;
- **Knuth's lagged Fibonacci generator** of random fractions (TAOCP 3.6, his `rng-double.c`, which the plugin runs unchanged);
- **Vigna's SplitMix64**, a generator of 64-bit integers (his `splitmix64.c`, which the plugin runs unchanged too).

Versions 1.2, 1.3 and 1.4 add the primitives of overrides of Pharo's own methods, in the package `VM-Plugins-Primitives-Overrides` of the submodule: the printing of SmallIntegers ([Printing integers](#printing-integers)), the shortest printing of Floats ([Printing Floats](#printing-floats), with Ulf Adams's Ryu), the reading of decimal numbers ([Reading numbers](#reading-numbers), with Eisel and Lemire's method) and the blocks of SHA-256 ([SHA-256 blocks](#sha-256-blocks)). Each answers exactly what Pharo's code answers, or fails, and Pharo's code runs. Version 1.4 also adds the lookups in method dictionaries behind the overrides of `Behavior>>#canUnderstand:` (and so `respondsTo:`) and `SystemNavigation>>#allImplementorsOf:` ([Method lookup](#method-lookup)), which answer nil where Pharo's code must answer. `primitive_strtok_r`, of every version, is also behind the override of `String>>#substrings:` ([Splitting](#splitting)).

The first four come from the UtilsPlugin of the `pharo-10` branch (2023–2024), which is ported here with the same module, primitive names and argument orders. The port checks every argument and fixes the old bugs (see [Changes from pharo-10](#changes-from-pharo-10)). SplitMix64 is new in version 1.1 of the plugin, and follows the conventions of Knuth's generator.

The Smalltalk side is the package `VM-Plugins-Primitives` of [massimo-nocentini/vm-plugins-primitives.st](https://github.com/massimo-nocentini/vm-plugins-primitives.st), the submodule `plugins/UtilsPlugin/vm-plugins-primitives.st`. Each of its methods tries the plugin first. On a VM without it, or when a primitive fails, the method answers through a Smalltalk twin (`UtilsPluginSmalltalk`), which gives the same result bit for bit (NaN payloads aside), or signals the error. So the code runs on any VM, and the plugin only makes it faster.

## Files

| Path | What |
|---|---|
| `plugins/UtilsPlugin/src/common/UtilsPlugin.c` | the VM glue: the module functions and the 16 primitives |
| `plugins/UtilsPlugin/src/engine/upEngine.c`, `include/common/upEngine.h` | the engine, without any VM header: fma, the splitter, the Bézier scheme, the wrappers of Knuth's generator and of SplitMix64, the printing of integers and Floats, the reading of decimal numbers, the compression function of SHA-256 |
| `plugins/UtilsPlugin/src/ryu/` | Ryu's `d2s.c` and its headers and tables, from github.com/ulfjack/ryu at commit 4c0618b, unchanged (the C tests check their SHA256), and its licences (`LICENSE-Apache2`, `LICENSE-Boost`) |
| `plugins/UtilsPlugin/src/engine/upRyu.c` | Ryu's `d2d` and `d2d_small_int`, which `upEngine.c` includes, with the one change of [Printing Floats](#printing-floats) |
| `plugins/UtilsPlugin/src/engine/upPow10.h`, `tools/pow10table.py` | the 128-bit powers of ten of the reading of numbers, and the script that writes them (the C tests check that they agree) |
| `plugins/UtilsPlugin/src/knuth/rng-double.c` | Knuth's file, unchanged (SHA256 `e8bc0a86…8c46fed`) |
| `plugins/UtilsPlugin/src/vigna/splitmix64.c` | Vigna's file, unchanged (SHA256 `675db831…8f23a45b`) |
| `plugins/UtilsPlugin/tests/` | the C tests (`run-c-tests.sh`, `enginetest.c`, `vignaref.c`), the Smalltalk loader and runner (`load-utils.st`, `run-st-tests.sh`), the CI probe (`ci-load.st`) |
| `plugins/UtilsPlugin/vm-plugins-primitives.st` | the submodule with the Smalltalk code |
| `tests/wasm/lanes/73-utils.sh`, `tests/wasm/st/utils-lane.st` | the WebAssembly lane |

## Building

`cmake/plugins.cmake` builds the plugin when `FEATURE_PLUGIN_UTILS` is on, as it is by default on every target. It is C99 with no dependency (libm for `fma`).

- **Native VMs:** a shared library, `libUtilsPlugin.so`, `.dylib` or `UtilsPlugin.dll`.
- **WebAssembly VMs:** the plugin is built in, and adds 13,337 bytes to `pharo-web.wasm` (3,718 with `gzip -9`; measured with and without `FEATURE_PLUGIN_UTILS` in one build tree). Version 1.3 adds 32,876 bytes more (16,173 with `gzip -9`; the same build at 1.2 and 1.3): most of it the tables of Ryu (10.7 KB) and the powers of ten (15.6 KB). Version 1.4 adds 1,754 bytes for `primitive_sha256` (336 with `gzip -9`; builds of 8b3597aa1 at 1.3 and of it with `primitive_sha256`) and 3,153 bytes for the lookups (406 with `gzip -9`; against a build of 1.3 with the same settings).
- **Turning it off:** `-DFEATURE_PLUGIN_UTILS=OFF`.

The engine is compiled with `-ffp-contract=off`, so the compiler fuses no multiply and add on its own. Every rounding is the one written in `up_bezier`, which the Smalltalk twin repeats. It is compiled with `src/` on its include path, for Ryu's headers (`"ryu/common.h"`). Ryu's licences go next to the plugin in the native zips (`LICENSE.ryu-Apache2`, `LICENSE.ryu-Boost`) and into `THIRD-PARTY-NOTICES.txt` of the WebAssembly VMs.

## Loading

```smalltalk
Metacello new
	baseline: 'VMPluginsPrimitives';
	repository: 'github://massimo-nocentini/vm-plugins-primitives.st:master/src';
	load
```

`BaselineOfVMPluginsPrimitives` has the groups `Core` (`VM-Plugins-Primitives`), `Tests` (`VM-Plugins-Primitives-Tests`) and `default` (both). From this repository, `plugins/UtilsPlugin/tests/load-utils.st` loads the submodule with Metacello (see [Tests](#tests)).

## API

| Message | Answer |
|---|---|
| `aFloat times: y plus: z` | `self * y asFloat + z asFloat`, rounded once: the Float nearest to the exact value, ties to even |
| `aNumber times: y plus: z` | `self * y + z` (exact for Integers and Fractions; `Float` overrides it) |
| `aString strtok: delimiters inclusive: false` | the maximal runs of characters that are not in `delimiters`, as `strtok_r(3)` |
| `aString strtok: delimiters inclusive: true` | every field between two delimiters, empty ones included, but an empty last one |
| `aString linesIncludeEmptySubstrings: aBoolean` | the lines of `#lines` (CR, LF and CR LF each end a line), without the empty ones unless `aBoolean` |
| `points bezierPointsAt: parameters` | an Array of the points of the Bézier curve of the control `points` at each parameter |
| `points bezierPointAt: t` | one of them |
| `UtilsPlugin deCasteljau: controlPoints into: curvePoints at: parameters` | stores the curve points in `curvePoints` (which may be `controlPoints`), answers `curvePoints` |
| `KnuthRandom seed: anInteger`, `KnuthRandom new` | Knuth's generator, a `Random`: `next`, `next:`, `nextInteger:`, `nextBetween:and:`, `shuffleBy:`… |
| `SplitMix64 seed: anInteger`, `SplitMix64 new` | Vigna's generator, a `Random` too, with the same protocol |
| `aSplitMix64 nextInteger64` | the next output, an Integer in [0, 2^64) |
| `aSplitMix64 next` | the top 53 bits of the next output times 2^-53, a Float in [0, 1) |
| `aSplitMix64 fill: aDoubleWordArray` | stores the next outputs in its elements, in order, and answers it |
| `aSplitMix64 nextIntegers64: n` | a new DoubleWordArray of the next n outputs |
| `UtilsPlugin isAvailable`, `UtilsPlugin info` | whether the VM has the plugin; `{ protocol. version. platform }` or nil |
| `UtilsPlugin pluginHidden: aBoolean` | with true, everything takes the Smalltalk way, as on a VM without the plugin (for tests and benchmarks) |

`delimiters` is a String (or Symbol), a ByteArray of character values, or any collection of Characters. The pieces are new Strings, ByteStrings for a ByteString receiver.

## Semantics

### Fused multiply-add

The result is that of C99's `fma` under IEEE 754 round-to-nearest, ties to even:

- **Signed zeros:** an exact zero is +0, except `(-0) + (-0)`. A non-zero result that rounds to zero keeps its sign.
- **Overflow:** a result beyond the largest Float is an infinity.
- **Infinities and NaNs** propagate as in IEEE 754. For example `1e308 * 10 + -inf` is `-inf`, where `1e308 * 10.0 + -inf` is a NaN.

The Smalltalk twin computes the exact value with Fractions, then rounds it with its own `floatNearest:`. It does not use `Integer>>#asFloat`, because Pharo 12's `LargeNegativeInteger>>#asFloat` does not always answer the nearest Float. The differential tests found such a case, which `testRoundingOfLargeIntegers` keeps.

### Splitting

Every character counts, NUL too.

- **Exclusive** (`inclusive: false`): the maximal runs of non-delimiters, never an empty piece.
- **Inclusive** (`inclusive: true`): every delimiter ends a field, so two adjacent delimiters make an empty field. A last field that is empty is dropped.
  - `'a␤'` answers `#('a')`, and `'a␤␤'` answers `#('a' '')`.
  - `''` answers `#()`, and `'␤'` answers `#('')`.
  - With the line ends as delimiters, these are the lines of a text, which is how `linesIncludeEmptySubstrings:` uses it.
- **CR LF:** `strtok:inclusive:` treats each character on its own, so `'a␍␊b'` split inclusively by CR and LF answers `#('a' '' 'b')`. `linesIncludeEmptySubstrings: true` answers `#lines` instead when the text has a CR LF.

**`String>>#substrings:`** (also behind `substrings`, whose separators are a CharacterSet) is overridden in `VM-Plugins-Primitives-Overrides` of the submodule, the same in Pharo 12 to 15: when the receiver is exactly a ByteString or a ByteSymbol and the separators exactly a ByteString or a ByteSymbol, it calls `primitive_strtok_r` with `inclusive: false` (`String>>#primSplitBytesBy:inclusive:`), whose answer is Pharo's: an Array of new ByteStrings, the maximal runs of the characters not among the separators, NUL and the characters above 127 as any other (Pharo's `copyFrom:to:` makes ByteStrings of a ByteSymbol too). An empty receiver answers a new empty Array at once (Pharo's code answers the contents of its stream: on Cog the call of the primitive cost more). For exactly a CharacterSet, the delimiters are the values whose byte of the set's map is not 0, as `CharacterSet>>#includes:` reads it for a character below 256 (`VMPrimitiveOverrides class>>#bytesOfCharacterSet:`). It keeps 8 maps, each as a set, a copy of its map and the bytes of that copy, and finds an entry by the identity of the set and an equal map, else by an equal map alone (so a new set with the same characters, as `CharacterSet separators` answers on each call, finds the bytes of an earlier one); a map not kept is copied into the set's slot or the next slot in turn, and Pharo's code answers that call; the bytes are read from the copy the next time. After more than 8 calls whose set was not kept and whose map was found nowhere (more sets in turn than slots; a map found in another set's entry clears the count), such a call looks for an equal map and keeps its own only every 16th time: with 4 kept maps, 6 sets in turn made each call compare and copy maps in vain, 1.3 to 2.3 times Pharo's time on Cog, and with 8 maps and no count, 10 sets in turn 1.8 to 3.4 times. The copy is taken before the bytes are read and they come only from it: with the bytes read from the live map before its copy, a set changed by another process between the reads raised SubscriptOutOfBounds, took NUL as a separator, or kept bytes that differed from the kept copy and gave wrong answers in later calls. With one kept set, any other set, and every new one, was read again in each call (about 5 µs on Cog, 16 µs in node): 4 to 23 times Pharo's time on short lines. A CharacterSet is taken from `VMPrimitiveOverrides strtokSetSize` characters on: 3 on Cog, where for 1 or 2 characters the check of the map and the calls cost more than Pharo's loop (`'a b'` 207 against 223 ns, `'ab'` 177 against 166), 1 on the interpreter (`'a'` 1.05 against 1.35 µs). On Cog a CharacterSet kept deep in the slots, or many sets in turn, make strings of 3 or 4 characters 1.1 to 1.6 times slower than Pharo's code (12 new sets in turn on `'ab c'`: 1.55 times; in node 1.25 times). Every other receiver (a WideString, a WideSymbol, a subclass of ByteString) and separators (a WideString, a WideCharacterSet, a subclass of CharacterSet, an Array, a Set, an Interval, a ByteArray, whose `includes:` of a Character is false, a single Character, which Pharo's code does not understand as a collection, nil) run Pharo's code, after a few comparisons of classes and no send. `VMPrimitiveOverrides usesStrtok` and `strtokSetSize`, class variables set at the load, by `hidden:` and at each start of the image, turn the primitive off without the plugin (`strtokSetSize` is then `SmallInteger maxVal`), so that no failing call is made.

### Bézier curves

The scheme is the one of the pharo-10 plugin. Q starts at P1; then for k from 1 to n−1:

- h := h · t(n−k) / (k(1−t) + h · t(n−k)), with h = 1 at first;
- Q := (1−h) Q + h Pk+1.

Each product-sum is fused. The points answered are new Points of Floats.

- **Exact values:** t = 0 answers the first control point, t = 1 the last one, and one control point answers itself.
- **Accuracy:** inside [0, 1] the result agrees with repeated linear interpolation to about 1e-11 relative (C tests, 100,000 random curves).
- **Outside [0, 1]** the curve is extrapolated. A zero divisor gives IEEE infinities and NaNs, never `ZeroDivide`; for example t = −1 on three points divides by zero.
- **Coordinates and parameters** may be any Numbers: they are taken `asFloat`.

### Knuth's generator

`KnuthRandom` is Knuth's `ranf_start` and `ranf_arr_next`. Each cycle calls `ranf_array(buffer, 1009)` and answers the first 100 fractions of the buffer; every fraction is in [0, 1).

- **Seeds:** only the low 30 bits of the seed count, as Knuth's `seed & 0x3fffffff`, and `seed` answers them.
- **Default stream:** `UtilsPlugin newKnuthState` is seeded with 314159, the seed Knuth's code uses when nothing seeded it.
- **`nextInteger: n`** is `(next × n) truncated + 1`, computed with the fraction's exact value, so it stays correct for any n.

The state is the `state` of `Random`: `{ ByteArray of the 100 doubles of ran_u. ByteArray of the 1009 doubles of the buffer. index of the next fraction }`, in the platform's byte order. It is plain objects, so a generator survives an image save, and a state may move between the plugin and the Smalltalk twin.

Knuth's own check holds through the plugin and through the twin: after `ranf_start(310952)` and 2009 cycles, `ran_u[0]` is `0.36410514377569680455`.

### SplitMix64

`SplitMix64` is the `next()` of Sebastiano Vigna's `splitmix64.c` (2015), a fixed-increment version of Java 8's `SplittableRandom`. Its state is one 64-bit integer x. Each output adds the odd constant `0x9e3779b97f4a7c15` to x, modulo 2^64, and answers a mix of the new x (two xorshift-multiplies and a xorshift). It passes BigCrush.

- **A permutation:** x moves by an odd constant and the mix is a bijection, so the 2^64 outputs of a period are the 2^64 integers of 64 bits, each once. A random sequence of 2^32 such values repeats one with a probability of about 40%; SplitMix64 never does, so it fails the tests based on collisions. For the same reason Vigna recommends it to fill the state of another generator from a seed: consecutive outputs never hold the same value twice, and are never all zero.
- **Seeds:** any integer, modulo 2^64 (Vigna: "the state can be seeded with any value"); `seed` answers it. A seed is the state itself: the first output of the seed s is the mix of s + 0x9e3779b97f4a7c15, the n-th that of s + n × 0x9e3779b97f4a7c15, and from 2^64 − 0x9e3779b97f4a7c15 the first state is 0, whose output is 0.
- **`nextInteger64`** answers the output as an Integer in [0, 2^64): a SmallInteger below 2^60, else a LargePositiveInteger.
- **`next`** answers the top 53 bits of the output times 2^-53, a Float in [0, 1). Every such value is a multiple of 2^-53, so the Float is exact (and a SmallFloat64 on 64-bit VMs); 0 gives +0.0.
- **`nextInteger: n`** is the output times n, divided by 2^64 and truncated, plus 1: the 64 bits of the output, for any n. `privateNextValue`, which `Random` uses, is its top 31 bits.
- **`fill:`** stores the next outputs in the elements of a DoubleWordArray, in order, with one primitive call (1.5 ns an output); `nextIntegers64: n` makes the DoubleWordArray. Use it to seed other generators.

The state is the `state` of `Random`, a DoubleWordArray of 1, as `Random` has in Pharo 12 to 15: its element is x, `state first` answers it, and it survives an image save. A state may move between the plugin and the Smalltalk twin, as Knuth's does.

The choices, against Knuth's generator, whose conventions it follows:

- **Vigna's file is included unchanged** (`src/vigna/splitmix64.c`, checked by its SHA256), by `upEngine.c`, which renames its global `x` and its `next` from outside (`#define`), with hidden visibility, as it does for Knuth's file; `up_splitmix64_next` copies a generator's state into x, calls `next()` and copies x back. The file declares `uint64_t next()` without a prototype: a call with no argument compiles without a warning under the plugin's flags (`-Wall`, and `-Wextra` in the C tests), with clang, gcc and emcc; in C23 it is a prototype.
- **No primitive seeds the state:** seeding stores the seed, in Smalltalk (`setStateFromSeed`). The plugin keeps no state between calls.
- **The state is Random's own kind of state**, a DoubleWordArray, read and written in place by the primitives, which take it as their argument, like `primitive_randomknuth_next`. The bytes of x are in the platform's order, as for any DoubleWordArray.
- **Three primitives:** one output as an Integer, one output as a fraction (no LargePositiveInteger is made for `next`), and a fill of a DoubleWordArray. The Integer is made by the glue (a SmallInteger, or a LargePositiveInteger allocated with `instantiateClassindexableSize`), not by the proxy's `positive64BitIntegerFor`, which allocates in eden only and aborts the VM when eden is full.

### Printing integers

`primitive_printinteger` (version 1.2) writes a SmallInteger as Pharo's printing of SmallIntegers does: the digits 0-9 and then A-Z, with a `-` before a negative value. It is the primitive of `SmallInteger>>#primPrintBase:length:mode:`, which the package `VM-Plugins-Primitives-Overrides` of the submodule sends from its overrides of `printStringBase:` (behind `printString`), `printOn:base:length:padded:` (behind `printOn:`, `printPaddedWith:to:` and the printing of LargeIntegers) and `printStringBase:nDigits:`. Those overrides run Pharo's code when the primitive fails.

The three modes:

- **mode 0:** at least `length` characters, spaces before the sign, as `printOn:base:length:padded: false`;
- **mode 1:** at least `length` characters, zeros after the sign, as `padded: true`;
- **mode 2:** exactly `length` digits, zeros first, as `printStringBase:nDigits:`, only for 0 ≤ self < base^length. Pharo's method quietly drops the high digits outside that range, so there the primitive fails and Pharo's code answers.

How it is implemented:

- **Bases.** The engine (`up_print_integer`) divides by constants for base 10, and shifts for 16 and the other powers of two. In WebAssembly a 64-bit division by a variable is the slow part.
- **SmallInteger minVal** is negated in unsigned arithmetic.
- **Allocation.** The String is made with `instantiateClassindexableSize` at its final size, and the digits are written into it.

### Printing Floats

`primitive_printfloat` (version 1.3) writes a Float in base 10 as Pharo prints it with its exact policy (`ExactFloatPrintPolicy`, the default value of `FloatPrintPolicy`). It is the primitive of `Float>>#primPrintMode:`, which `VM-Plugins-Primitives-Overrides` sends from its overrides of:

- `Float>>#printOn:base:` (behind `printOn:`, `displayString` and the printing of collections), for base 10 when the policy is exactly an `ExactFloatPrintPolicy`;
- `Number>>#printStringBase:` (behind `printString`), for a Float in base 10 with that policy: it answers the String without a stream;
- `Float>>#absPrintExactlyOn:base:` (behind `storeOn:`, and behind `printOn:base:` with a subclass of the policy), for base 10.

The methods of Pharo 12, 13, 14 and 15 are the same. Other bases, `InexactFloatPrintPolicy` (`absPrintInexactlyOn:base:`), infinities and NaNs (`Float infinity`, `Float nan`) keep Pharo's code.

What it writes, as Pharo's `absPrintExactlyOn:base:` does (Burger and Dybvig's free format, with exact integers):

- **The digits:** the fewest that read back as the Float. The bounds of its interval count when its significand is even. Below a power of two the interval is half as wide, but in the smallest binade of normal Floats. Of two candidates, the nearer one; a tie between them rounds up, as Pharo's `r*2 >= s`.
- **The layout:** with the digits d1 d2 … and the exponent k of 0.d1d2… × 10^k, fixed notation when k is in −3..6 (`0.000123`, `0.5`, `123.0`, `123.45`, `123456.0`); otherwise one digit, the point, the other digits or `0`, then `e` and k − 1 (`1.0e6`, `1.234567e6`, `1.0e-5`, `5.0e-324`, `1.7976931348623157e308`).
- **Mode 0** writes the characters of `absPrintExactlyOn:base:`, for a Float > 0. **Mode 1** those of `printOn:base:`: a `-` when the sign bit is set, and `0.0` and `-0.0` for the zeros.

How it is implemented:

- **Ryu.** The digits are those of Ryu's `d2d` (Ulf Adams, "Ryū: fast float-to-string conversion", PLDI 2018), in `src/engine/upRyu.c`, with one change: Ryu rounds an exact tie (`…50…0`) to even, Pharo rounds it up. The two choose different digits for 4,965 of 20,000,000 random bit patterns (one in about 4,000), all ties, such as 24.3305206298828125: Pharo prints `24.330520629882813`, Ryu `24.330520629882812`. Everything else is Ryu's, which agrees with the model of Pharo's method on every Float tested (see [Tests](#tests)).
- **Integers below 2^53** take Ryu's small-integer path, their trailing zeros moved to the exponent.
- **Allocation.** At most 25 characters, in a String of its final size.

### Reading numbers

`primitive_parsenumber` (version 1.3) reads the number at the position of a `ReadStream` on a ByteString as `NumberParser` reads it, when it is a decimal SmallInteger or Float whose value it settles, and sets the stream's position after it. It is the primitive of `ReadStream>>#primNextNumberMode:maxExponent:`, which `VM-Plugins-Primitives-Overrides` sends from its overrides of:

- `Number class>>#readFrom:` (behind `String>>#asNumber`, `Number readFromString:` and `Float readFrom:`) and `#readFrom:ifFail:`, `Integer class>>#readFrom:base:` (behind `Integer readFrom:`, base 10 only) and `#readFrom:ifFail:`, for a ByteString or a ReadStream on one, before they make a NumberParser;
- `NumberParser>>#nextNumber` (behind `NumberParser parse:`, `isNumber:` and the literals of the compiler), `#nextIntegerBase:` (base 10) and `#nextIntegerBase:ifFail:`, when the parser is a `NumberParser` (not a subclass, which may change its grammar) and its stream a `ReadStream`.

These methods are the same in Pharo 12 to 15. Two that they call differ: `nextElementaryLargeIntegerBase:` (Pharo 13 to 15 read `_` separators) and `makeIntegerOrScaledIntegerOrFloat` (Pharo 15 reads `1e-2` as a Fraction): the primitive refuses every input on which they would answer otherwise, so each version's own code reads those.

What it reads:

- **Mode 0, as `nextNumber`:**
  - `[-]digits`: an Integer;
  - `[-]digits` then `e`, `d` or `q` and digits: the Integer times a power of ten;
  - `[-]digits.digits`, then optionally `e`, `d` or `q`, an optional `-` and digits: a Float.
- **Mode 1, as `nextIntegerBase: 10`:** `[-]digits`.
- **Where it stops**, as Pharo: before a point that no digit follows (`12.e5` reads 12), before an exponent letter that no digit follows (`1.5e+5` and `1.5E5` read 1.5), and after the exponent's digits, without looking for a scale (`1.5e2s2` reads 150.0). `-0` is 0, `-0.0` is `Float negativeZero`.
- **The Floats** are correctly rounded, ties to even, as Pharo's `Integer>>#asFloat` and `Fraction>>#asFloat` round its exact value:
  - Clinger's fast path: a decimal of at most 2^53 and an exponent in −22..22 is one IEEE multiplication or division of two exact doubles;
  - otherwise the first 19 significant digits w and the exponent q, and Eisel and Lemire's method: the product of w (shifted to 64 bits) and the 128 bits t of 10^q, rounded down (`src/engine/upPow10.h`, exact for 0 ≤ q ≤ 55), is within 2^64 units of its 192 bits of the exact value. The primitive answers when no rounding boundary of the 53 bits is within that distance, or when the product is exact and not a tie;
  - with more than 19 significant digits, w and w + 1 must round to the same Float.

It fails, the stream unchanged, and Pharo's code reads the characters:

- no digit (`NaN`, `Infinity`, `+5`, ` 5`, `.5`), a radix (`16rFF`), a scale (`1.5s2`, `1s`, `1.5s`);
- a `_` next to the number: Pharo 13 to 15 read `1_000` as 1000 and refuse `1_`, Pharo 12 reads 1;
- a negative exponent without a fraction (`1e-2`: Pharo 12 to 14 compute it with Floats, Pharo 15 as a Fraction, made an Integer or a Float);
- an exponent above the setting `NumberParser maxExponent` (Pharo's error);
- an Integer above SmallInteger maxVal in magnitude (a LargeInteger);
- a Float that would be subnormal, infinite, or zero from digits that are not all zeros;
- the rare decimals too close to a rounding boundary, ties among them (`9007199254740993.0`, which is 2^53 + 1).

### SHA-256 blocks

`primitive_sha256` (version 1.4) runs the compression function of SHA-256 (FIPS 180-4, 6.2.2) on whole blocks of 64 bytes of a ByteArray or a ByteString, from any index, and updates the 8 hash values H0 to H7, a WordArray, in place. The words of a block are read big-endian with shifts, so the answer does not depend on the byte order of the machine. It pads nothing: the image pads the last block. It is the primitive of `VMPrimitiveOverrides class>>#primSHA256:bytes:from:to:`, which `VM-Plugins-Primitives-Overrides` sends from its overrides of:

- `SHA256>>#hashStream:` (behind `SHA256 hashMessage:`, `SHA256 hashStream:` and `HMAC`): when the stream is exactly a `ReadStream` on a ByteArray or a ByteString, not at its end, one call hashes the whole blocks before the last one straight from the collection; the last 1 to 64 bytes are copied, and Pharo's `processFinalBuffer:bitLength:` pads them. The stream is left at its end and the SHA256's registers hold the final values (`totals` nil), as Pharo's loop leaves them.
- `SHA256>>#processBuffer:`, for the blocks of any other stream (a file, a `ZnBufferedReadStream`) and the padded last blocks: a ByteArray of 64 is hashed into the 8 registers (`ThirtyTwoBitRegister`s), through a WordArray.

Both run Pharo's code, unchanged, for a subclass of SHA256 or of ReadStream (which may hash or read otherwise), for other collections and buffers, for a read-only stream, a position or a readLimit that is not a SmallInteger, registers that Pharo's code does not make, and when the primitive fails. A read-only register gets its halves in the order of Pharo's `+=` (hi, then low), so it raises the same `ModificationForbidden`. `VMPrimitiveOverrides hasSHA256`, asked for each block, reads a class variable: the lookup in the Dictionary of `plugins` it replaced made Pharo's SHA-256 0.5 to 1.6% slower on a VM without the primitive, and cost a fifth of a block on the plugin's fast path. Pharo's `SHA256` keeps its state in 8 `ThirtyTwoBitRegister`s of two 16-bit halves, and computes each of the 64 rounds of a block with about 40 sends on them; it has no literal state, so the trap of MD5 (a read-only literal that the primitive cannot write) does not arise: the state the primitive writes is a new WordArray, and the message it reads may be read-only. Pharo 15 has no sender of `SHA256` outside its tests: user code (`HMAC`, signatures, content hashes) gains, the IDE does not.

### Method lookup

`primitive_canunderstand` and `primitive_implementors` (version 1.4) read method dictionaries as Pharo's code reads them, for two overrides of `VM-Plugins-Primitives-Overrides`, the same in Pharo 12 to 15:

- `Behavior>>#canUnderstand:` (behind `Object>>#respondsTo:`, which asks `self class canUnderstand:`) sends `VMPrimitiveOverrides class>>#primCanUnderstand:in:checks:`, `primitive_canunderstand`: whether the dictionary of the receiver or of one of its superclasses has the selector;
- `SystemNavigation>>#allImplementorsOf:` sends `allBehaviors` once and gives the answer to `VMPrimitiveOverrides class>>#implementorsOf:in:checks:`. Fewer than 12 behaviors are selected by Pharo's expression in the override itself. For an OrderedCollection of at least `implementorsMinimum` behaviors (48 on Cog, 12 on the other VMs, where the fixed cost of a call measured more than the sends it saves), while `OrderedCollection`'s own dictionary still has the method of `select:thenCollect:` that the package found when it was loaded (`implementorsLoop`: a changed, recompiled or instrumented `select:thenCollect:` is then sent, as Pharo's code sends it), `OrderedCollection>>#implementorsOf:checks:` runs the loop of `OrderedCollection>>#select:thenCollect:`, one element after the other, on the collection's own array: `primitive_implementors` answers, from an index to the end, the behaviors whose own dictionary has the selector up to the first element it does not read, and that element's index last. The loop sends `>>` to the behaviors selected, then `includesSelector:` (and `>>`) to that element, and calls the primitive again from the element after it, as the array is then. So the messages reach the elements in the order in which Pharo's code sends them, and what a class side that overrides one of them changes is seen by the elements after it. Smaller collections, and other kinds of collection, run Pharo's expression.

Each dictionary is read as `Behavior>>#methodDict`, `Dictionary>>#includesKey:`, `MethodDictionary>>#at:ifPresent:` and `MethodDictionary>>#scanFor:` read it: a nil `methodDict` is an empty dictionary; the keys (the indexable slots) are probed from `hash \\ array size + 1` to the end, then from 1, up to the selector or a nil key; the selector is there when the value at that index of the array is not nil. The hash is the identity hash in the selector's header, which `ProtoObject>>#basicIdentityHash` answers.

**The checks.** Pharo's code reads a dictionary by sending messages to the behavior, to the dictionary and to the selector; the primitives read the slots `superclass` and `methodDict` and the dictionary itself only where those sends would run the methods the image passes, in the last argument `checks`, an Array `{ MethodDictionary. Behavior. behaviorPairs. dictionaryPairs. selectorPairs }` whose pairs Arrays hold selector, method, selector, method (`VMPrimitiveOverrides class>>#checksOf:dictionary:`):

- for `canUnderstand:`, `classAndMethodFor:do:ifAbsent:`, `withAllSuperclassesDo:`, `superclass`, `compiledMethodAt:ifPresent:` and `methodDict` with `Behavior`'s methods, then `at:ifPresent:`, `findElementOrNil:`, `scanFor:` and `basicAt:` with those that `MethodDictionary` finds;
- for `allImplementorsOf:`, `includesSelector:`, `methodDict`, `>>` and `compiledMethodAt:`, then `includesKey:`, `scanFor:`, `basicAt:`, `at:`, `at:ifAbsent:` and `findElementOrNil:`;
- for both, `basicIdentityHash`, which `scanFor:` sends to the selector, with the method that `ByteSymbol` finds (`ProtoObject`'s primitive).

The methods are those of the image when the package was loaded (`VMPrimitiveOverrides class>>#resetLookup` takes them again). Before it reads a behavior, a primitive looks each selector of `behaviorPairs` up from the class of that behavior as the VM would: from the class through its superclasses, each dictionary a `MethodDictionary` with as many keys as its array has slots, searched as `StackInterpreter>>#lookupMethodInDictionary:` searches it: one of 9 keys or fewer (`methodDictLinearSearchLimit` 8) from its first key to its last, so that a key out of its place is found and the first of two equal keys is taken (one pass for all the selectors), a larger one from the selector's hash masked by the number of keys up to a nil key; the lookup must stop at the method given. A nil `methodDict` on the way (the VM would send `cannotInterpret:`), a key whose method is nil (the VM would run nil), a selector found nowhere or another method make the primitive not read that behavior: `primitive_canunderstand` answers 1, `primitive_implementors` stops there and answers that element's index. The selectors of `selectorPairs` are looked up from the class of the selector in the same way: a selector whose class overrides `basicIdentityHash` makes both answer nil. A forwarder on any of these lookups (a superclass, a dictionary, its array, a key, a value: the VM follows it, a plugin cannot) makes the primitives answer nil, not 1 or 0: a dictionary of `Behavior` or `Object` that grew (`MethodDictionary>>#grow` ends with `becomeForward:`, and the class's slot holds the forwarder until the VM's lookup or a full garbage collection follows it) leaves the checks in place. The selectors of `dictionaryPairs` are looked up from `MethodDictionary`. So a class side that overrides `methodDict`, `superclass` or `>>` (or Pharo 15's `Extension`, which overrides `includesSelector:`), a superclass that is not a behavior, or a selector with a hash of its own make Pharo's code answer.

**The answer 1.** `primitive_canunderstand` answers 1 when Pharo's code must answer for the receiver whatever the selector: the lookup of `behaviorPairs` from the class of the receiver, or of one of its superclasses, fails below the anchor (a class side that overrides `superclass`, `methodDict`...), or goes through more than 64 classes (a metaclass chain longer than the 64 levels a kept lookup holds; that failure is kept too). `canUnderstand:` then keeps the receiver (`VMPrimitiveOverrides class>>#lookupAnswer:for:checks:`), and `lookupChecksFor:` answers nil for it, so that its next calls run Pharo's code after one send, without the primitive, until `updateLookup` or an announced change of a method of a selector of the checks forgets the kept behaviors (`lookupFallbacks`). The first one is kept in `LookupFallback`, which costs the other calls one comparison; the next ones in a WeakArray of 1,024 slots, made for the second one, in the first free slot of the 8 from the slot of the identity hash on (`lookupFallbackSlotOf:`: a class's index in the VM's table of classes, masked by 1,023; `lookupChecksFor:` searches the same slots up to a free one), so that classes that take turns are all kept, also when their indexes differ by a multiple of 1,024. The identity hash is read by primitive 175 with the behavior as its argument (`behaviorHashOf:`): no message is sent to the behavior, whose class side may override `basicIdentityHash`. On Cog `ProtoObject` is treated as a kept behavior (`lookupRoot`, which `LookupFallback` holds while no behavior is kept; the first kept one then goes into the slots): Pharo's code, which reads its one method dictionary, is faster there than the call of the primitive (300,000 `ProtoObject canUnderstand: #zork` 32 ms, 46 through the primitive; in node 111 through the primitive, 141 with Pharo's code). The removal of a class from the system (`classRemoved:`) forgets the first kept behavior too, which `LookupFallback` holds strongly; the slots hold theirs weakly. A receiver that is not a behavior (nil, when `Behavior>>#canUnderstand:` runs by reflection) is nil: Pharo's code sends it `classAndMethodFor:do:ifAbsent:`.

**Checks that no longer hold.** When a lookup of `behaviorPairs` fails at `Behavior` (the second element of `checks`) or above it, or a lookup of `dictionaryPairs` fails, it would fail for every behavior: a method of `Behavior` or `MethodDictionary` was changed. Both primitives then answer 0, and the overrides drop these checks (`VMPrimitiveOverrides class>>#lookupFailed:`): `canUnderstand:` and `allImplementorsOf:` run Pharo's code after one send (`lookupChecks`, `implementorsChecks`, nil), instead of a lookup that fails at every call. `VMPrimitiveOverrides class>>#verifyLookup` compares the methods of the checks with those that `lookupSelector:` finds, and keeps the checks that still hold; it runs when the image starts and when a method of one of their selectors is added, changed or removed (`SystemAnnouncer`) in a class that the lookups go through (`lookupClasses`: `Behavior`, `MethodDictionary`, `ByteSymbol` and their superclasses; a method of another class changes none of them), so a recompiled method of `Behavior` drops the checks at once. They come back with the method they name, with a method of the same code (`lookupMethod:sameAs:`: a CompiledMethod of the same class and selector with the same header, bytecodes and literals, the blocks among them compared by their own code, CompiledBlocks and, from Pharo 14, the BlockClosures of clean blocks, and the literal of the selector or the properties left out, since pragmas and the caches that tools add there, such as Pharo 13's `#bcToASTCache`, run nothing: what a recompile of the same source gives; `verifyLookup` then takes the checks of the methods that the lookups find in place of the old ones), or with `resetLookup`. `OrderedCollection>>#select:thenCollect:` (`implementorsLoop`) is taken again in the same way, also when its change is announced.

`primitive_implementors` keeps the classes it has looked up during the call in a set that grows (the classes on the paths of the lookups are not bounded by the number of elements: a class 200 levels deep has as many metaclasses), so that each metaclass's dictionary is probed once; the table of the set is kept from call to call, emptied by a new stamp. Both primitives keep, from call to call, the lookups of `dictionaryPairs` from `MethodDictionary` and of `selectorPairs` from the classes of the selectors, and `primitive_canunderstand` those of `behaviorPairs` from the classes it meets (64 of them), those that reach the methods and those that do not: for each class, the path of classes walked up to the one where every selector was found, or where the lookup failed, with what each level held: its superclass, its `methodDict`, that dictionary's array and tally, and where the selectors were found (and where the probe that failed stopped) with their methods. A path is used again only when every level still holds the same, while no garbage collection has run (`statNumGCs`, which counts scavenges too: objects may have moved) and for the same `checks` Array. `MethodDictionary>>#at:put:` of a new key changes the tally, `removeKey:` puts a copy of the array, a growth makes a new dictionary (`becomeForward:`), `methodDict:` and a new superclass change the slots: these are all seen. A key stored with `basicAt:put:` into a dictionary on the path, with the tally and the array left as they were, is not, nor a key made a forwarder to another one there (`becomeForward:`).

The primitives read the dictionaries; Pharo's code runs through the VM's method caches. They part only when the two disagree: after `basicSuperclass:` (or `instVarAt:put:` of a superclass), which flushes no cache, the VM may still run a method of the class's old superclasses until a `flushCache` of the selector, while the primitives already read the new chain (a class side that overrides `methodDict` above the old superclass: Pharo's code answers false, the primitive true). `superclass:` and the class builder flush the caches.

Both answer nil, and Pharo's code answers, for:

- a selector that is immediate (a SmallInteger, a Character, a SmallFloat64), or that has no identity hash yet: `basicIdentityHash` would give it one, and a Symbol in no dictionary may have none until then;
- a dictionary that is not a `MethodDictionary` or not shaped as one (indexable pointers, the slots `tally` and `array`), an array that is not an Array or is empty, fewer keys than the array has (`basicAt:` would fail) (for `primitive_implementors`, that element is asked);
- a table full of other keys (`scanFor:` answers 0, and Pharo's code fails);
- a forwarder met as a behavior, a superclass, a dictionary, a key or a value: Pharo's `basicAt:` and the VM's lookup follow it, the plugin cannot (after `becomeForward:` of a key, the first call of Pharo's code fixes the slot; on the lookups of the checks too, for `primitive_implementors` the whole call);
- a receiver that is not a behavior (`primitive_canunderstand`), and a chain of more than 1024 superclasses.

They fail, with `#'bad argument'`, only for arguments of the wrong kind: `checks` not an Array of 5, a first element that is not a class whose instances are indexable pointers with at least 2 named slots (as `MethodDictionary`), an immediate second element, a pairs Array that is not an Array of 1 to 8 pairs, an immediate method, `behaviors` not an Array, the indexes `start` and `stop` not SmallIntegers with 1 ≤ start ≤ stop + 1 and stop ≤ the size of `behaviors`. The slots and headers are read directly, as Spur lays them out (the class index, the format, the number of slots, the identity hash, a forwarder's class index 8), on 64-bit and 32-bit, little-endian; the format and the number of slots of a dictionary are checked before its slots are read. `Behavior>>#includesSelector:` itself is not overridden: one dictionary is a short loop, and a primitive measured no faster on Cog and in node (see [Speed](#speed)).

## Primitive contract

Module `UtilsPlugin`, protocol 1 (`primitive_info`), version `UtilsPlugin 1.4`.

- **Version 1.1** adds the three primitives of SplitMix64 and changes none of the others. With a plugin of version 1.0 they fail, and `SplitMix64` answers through its Smalltalk twin.
- **Version 1.2** adds `primitive_printinteger` (see Printing integers) and changes none of the others. With an older plugin it fails, and the overrides that call it run Pharo's code.
- **Version 1.3** adds `primitive_printfloat` and `primitive_parsenumber` (see Printing Floats and Reading numbers) and changes none of the others. With an older plugin they fail, and the overrides that call them run Pharo's code.
- **Version 1.4** adds `primitive_sha256` (see SHA-256 blocks), `primitive_canunderstand` and `primitive_implementors` (see Method lookup). With an older plugin they fail, and the overrides that call them run Pharo's code. It also refuses a CompiledMethod where `primitive_strtok_r` and the Knuth generator take an object of bytes: the proxy's `isBytes` is true for a CompiledMethod, whose `firstIndexableField` is NULL, and 1.3 read (and, for a Knuth state, would write) from address 0, a crash natively and the bytes at address 0 in the WebAssembly VM. Nothing else of them changes.

The primitives check all their arguments before writing anything: the argument count, then the kinds, the sizes and read-only. They fail with these codes:

- `#'bad number of arguments'`;
- `#'bad receiver'` and `#'bad argument'`;
- `#'no modification'` when an argument they would write is read-only;
- `#'insufficient object memory'` when an allocation failed (the VM retries after a GC);
- `#'insufficient C memory'`;
- `#'inappropriate operation'` when `primitive_parsenumber` does not read the characters (see Reading numbers).

The image's methods then answer through the Smalltalk twin. A forwarder is not of the kind expected; the accessor depths make the VM follow the forwarders and retry.

| Primitive | Receiver, arguments | Answer | Depth |
|---|---|---|---|
| `primitive_info` | – | `{ 1. 'UtilsPlugin 1.4'. 'native' or 'emscripten' }` | 0 |
| `primitive_printinteger` | a SmallInteger; a SmallInteger `base` in 2..36; a SmallInteger `length` in 0..2^24; a SmallInteger `mode` in 0..2 | a new ByteString, the receiver printed (Printing integers); `#'bad argument'` also for mode 2 with a negative receiver or more than `length` digits | 0 |
| `primitive_printfloat` | a Float; a SmallInteger `mode`, 0 or 1 | a new ByteString, the receiver printed (Printing Floats); `#'bad argument'` also for an infinity, a NaN, and in mode 0 a receiver that is not > 0 | 0 |
| `primitive_parsenumber` | a writable object whose first three slots are those of a ReadStream: a ByteString `collection`, SmallIntegers `position` and `readLimit` with 0 ≤ position ≤ readLimit ≤ the collection's size; a SmallInteger `mode`, 0 or 1; a SmallInteger `maxExponent` | the SmallInteger or Float read (Reading numbers), the receiver's position set after it; `#'inappropriate operation'`, the receiver unchanged, for characters it does not read | 1 |
| `primitive_sha256` | any; a writable object of 8 32-bit words `state` (a WordArray); an object of bytes `bytes` (a ByteArray, a ByteString; read-only or not; not a CompiledMethod); SmallIntegers `start` and `stop` with 1 ≤ start, start − 1 ≤ stop ≤ the size of bytes, and stop − start + 1 a multiple of 64 | `state`, updated by the (stop − start + 1) / 64 blocks of bytes from start (SHA-256 blocks); `#'no modification'` for a read-only state | 0 |
| `primitive_canunderstand` | any; a `selector`; a `behavior`; `checks`, an Array `{ MethodDictionary. Behavior. behaviorPairs. dictionaryPairs. selectorPairs }` (Method lookup) | true or false, as `Behavior>>#canUnderstand:`; nil when Pharo's code must answer; 1 when it must for this `behavior` whatever the selector; 0 when the checks hold for no behavior (Method lookup) | 0 |
| `primitive_implementors` | any; a `selector`; an Array `behaviors`; SmallIntegers `start` and `stop`, 1 ≤ start ≤ stop + 1, stop ≤ its size; `checks`, as above | a new Array, in the order of `behaviors` from `start` to `stop`, of the elements whose dictionary has `selector`, up to the first element not read, whose index (from 1) is then last; nil when Pharo's code must answer; 0 when the checks hold for no behavior (Method lookup) | 0 |
| `primitive_fma` | a Float; Floats `y`, `z` | the Float `fma(self, y, z)` | 0 |
| `primitive_strtok_r` | a byte string; a byte string or ByteArray `delimiters` (neither a CompiledMethod); a Boolean | an Array of new ByteStrings | 0 |
| `primitive_decasteljau` | any; an Array of Points (coordinates Floats or SmallIntegers), non-empty; a writable Array at least as large as the parameters; an Array of Floats or SmallIntegers | the receiver, with the new Points stored | 2 |
| `primitive_randomknuth_init` | – | a new state seeded with 314159 | 0 |
| `primitive_randomknuth_start` | an object whose slot 1 is a state and slot 2 a SmallInteger seed (a `KnuthRandom`) | the receiver, its state seeded, with an empty buffer | 2 |
| `primitive_randomknuth_next` | any; a state | the next fraction, a Float; the state advanced | 1 |
| `primitive_splitmix64_next` | any; a SplitMix64 state | the next output, an Integer in [0, 2^64); the state advanced | 0 |
| `primitive_splitmix64_nextfloat` | any; a SplitMix64 state | the top 53 bits of the next output times 2^-53, a Float in [0, 1); the state advanced | 0 |
| `primitive_splitmix64_fill` | any; a SplitMix64 state; a writable DoubleWordArray of at least one element, not the state | the DoubleWordArray, its elements the next outputs in order; the state advanced as many times | 0 |

A state of Knuth's generator is valid when:

- it is an Array of 3;
- it holds byte objects (not CompiledMethods) of 800 and 8072 bytes;
- its cursor is a SmallInteger in 1..101;
- all three are writable.

A state of SplitMix64 is valid when it is a writable DoubleWordArray of one element. The proxy has no test of an object's format: the glue takes the objects of bits that are neither bytes nor 32-bit words and have 8 bytes per element, which are those of 64-bit elements but for an empty one (an empty array of 16-bit elements has 0 bytes per element too), so `primitive_splitmix64_fill` refuses an empty DoubleWordArray; `SplitMix64>>fill:` then answers through the twin, which fills nothing. The array to fill and the state must be two objects.
Allocation uses only `instantiateClassindexableSize`, which falls back to old space when eden is full, plus immediates. A Float outside the SmallFloat64 range is a BoxedFloat64 the glue fills itself: the proxy's `floatObjectOf` allocates in eden only, and aborts the VM when eden is full. Spur collects no garbage inside a primitive, so the oops held in C stay valid.

When an allocation fails, two primitives may already have done part of their work:

- `primitive_decasteljau` may have stored some of its points;
- `primitive_randomknuth_next` leaves the state consistent: the retry answers the same fraction.

`primitive_splitmix64_next` and `primitive_splitmix64_nextfloat` advance the state only once their answer is made, so the retry answers the same output; `primitive_splitmix64_fill` allocates nothing. `primitive_parsenumber` makes its Float before it sets the position, so the retry reads the same number.

Knuth's and Vigna's code keep their states in globals. The engine copies each generator's state into them before their functions run and out after: the VM runs primitives on one thread.

## Tests

### C

`sh plugins/UtilsPlugin/tests/run-c-tests.sh [--build <dir>] [--cc <compiler>]` first checks that `src/knuth/rng-double.c` is Knuth's file, `src/vigna/splitmix64.c` Vigna's and the files of `src/ryu` Ryu's (their SHA256), and, with python3, that `src/engine/upPow10.h` is what `tools/pow10table.py` writes. It then runs `enginetest.c` in two lanes:

- **`engine`:** with the plugin's flags: 29,614,679 checks, with clang and with gcc;
- **`engine-asan`:** under AddressSanitizer and UBSan at `-O1`, with a tenth of the random Floats and decimals (`enginetest --quick`): 20,648,581 checks with clang, 20,647,947 with gcc (the random inputs of the older tests are drawn in an order that the compilers choose).

The checks:

- **Knuth's generator:** against `rng-double.c` compiled on its own, with its globals and `ranf_arr_next`, for 10 seeds × 25,000 fractions, with a second generator interleaved; Knuth's own check value; reseeding; the 30-bit seed.
- **SplitMix64:** the known outputs of 4 seeds (0, whose first outputs are those of the file as it is, `0xe220a8397b1dcdaf`, `0x6e789e6aa1b965f4`, `0x06c45d188009454f`; 1234567, `0x599ed017fb08fc85`…; 2^64 − 1; 2^64 − gamma, where the state wraps to 0); 64 seeds × 20,000 outputs against `splitmix64.c` itself (`vignaref.c` includes it unchanged and sets its static x), with a second generator interleaved, and against the closed form, the n-th output is the mix of seed + n × gamma modulo 2^64; the fill against repeated outputs (200 random lengths, and 0); the fraction (exact, in [0, 1), +0 for 0, 1 − 2^-53 at most).
- **The splitter:** 19 fixed cases and NUL; 200,000 random strings against a model of each mode, and the exclusive mode against glibc's `strtok_r`.
- **The Bézier scheme:** against repeated linear interpolation on 100,000 random curves, and the end points exactly.
- **fma:** its special cases.
- **Printing integers:** `up_print_integer` against a plain model of Pharo's methods. The inputs: 21 special values (0, ±1, the bounds of SmallIntegers and of 64-bit integers, powers of 10) and 20,000 random ones of every magnitude and sign, in every base from 2 to 36, every mode, and random lengths. It also checks that nothing is written past the answer, and the refusals.
- **Printing Floats:** `up_print_float` against a model of `Float>>#absPrintExactlyOn:base:` for base 10, written line by line with exact integers of 3,584 bits (its estimate of the exponent from Pharo's `reciprocalLogBase2`, its correction, its digit loop and its layout), in both modes and with the sign: the smallest and largest subnormals and normals, every power of two from 2^-1074 to 2^1023 and its two neighbours, the doubles nearest 10^-325 to 10^308 and their neighbours, i / 7.0, i, i / 1000 and i × 10^15 for i up to 20,000, and 1,000,000 random bit patterns (1,093,163 Floats). Then 20,000,000 random bit patterns against Ryu as written (`src/ryu/d2s.c`, compiled on its own): the digits differ on 4,965, each a tie that the model rounds up as Pharo, where Ryu rounds to even. 5,000,000 printed Floats read back with glibc's `strtod` (correctly rounded) as the same bits. Nothing is written past the answer; zeros, negatives in mode 0, infinities, NaNs and unknown modes are refused.
- **Reading numbers:** 97 cases of the grammar (each answer, its kind, its value or its refusal, and where it stops), numbers inside a text and cut by the limit, the setting maxExponent, the 30-bit SmallIntegers; 200,000 printed Floats read back (the subnormals refused); 1,600,634 random decimals of 1 to 45 digits before and after the point and exponents up to 359, compared with `strtod` and `strtoll` when answered (1,484,040 are, the others have exponents out of range or too many digits to settle, or are LargeIntegers); and 590,661 decimals near the middle of two Floats: the exact middle, all of its up to 767 digits (a tie), and the middle cut, changed or extended at its 17th to 40th digit (59,086 answered, all as `strtod`).

- **SHA-256 blocks:** 1,134 checks. The messages of NIST's vectors (FIPS 180-4's `abc`, the empty message, the 448- and 896-bit ones and a million `a`; and the additional ones of SHA2_Additional.pdf, but the one of 512 MiB: 1 and 4 bytes, 55, 56, 57, 64, 1,000 and 1,000,000 zeros, 1,000 `A`, 1,005 `U`), padded by the test and hashed in one call and block by block, against the digests (computed again with Python's hashlib); 1,101 random messages of 0 to 1,100 bytes, also at an odd address, whose 1,101 digests have the SHA-256 that hashlib computes from the same xorshift bytes; 100 blocks hashed in calls of 1 to 7 blocks and in one, and a call of no block.

`enginetest --vectors` prints the reference values that the Smalltalk tests check: fractions of Knuth's generator, outputs and first fractions of SplitMix64.

**Mutations** that the tests catch: Ryu's rounding of ties to even put back (268 failures of the comparisons with the model; and `testFloatPrinting` of the Smalltalk tests fails on 24.330520629882813); a tie read as a rounding up instead of a refusal (1,408 failures against `strtod`, and `testNumberReading` fails on `9007199254740993.0`); the fixed notation up to an exponent of 7 (`testFloatPrinting`, on `1.0e6`); a `_` after the digits read as the end of the number (`testNumberReading` on Pharo 15, `1_000`); in SHA-256, Σ1's rotation by 25 made 24, σ1's shift by 10 made 9, or the last round constant changed (31 failures each), and a state changed only in calls of more than 20 blocks (5).

### Smalltalk

`sh plugins/UtilsPlugin/tests/run-st-tests.sh <vm-dir> <image.zip>` copies the image, loads the groups `Core Tests` from the submodule with `load-utils.st`, and runs `VM-Plugins-Primitives-Tests`. The load checks for undeclared variables and one known answer per feature. The runner requires the image to find the plugin when the VM directory has it (`UP_EXPECT_PLUGIN`), so that its tests do not skip themselves.

The 89 tests include:

- **The features on both backends** (`#plugin` and `#smalltalk`, a `ParametrizedTestCase`): fma, splitting, Bézier curves, `KnuthRandom`, with Knuth's check and reference fractions, and `SplitMix64` (`UtilsPluginSplitMix64Test`), with the outputs 1, 2, 3, 100 and 1000 of 5 seeds, the fractions, the seeds modulo 2^64, the wrap of the state, the fill and the protocol of `Random`.
- **`UtilsPluginDifferentialTest`:** the primitives against their twins on 40,000 fma cases (every magnitude, near-cancellations, specials), 20,000 splits, 3,000 curves (inside and outside [0, 1], NaNs, infinities), 30 Knuth streams and 60 SplitMix64 streams of 300 outputs and fractions (seeds of every size) that move between the plugin and the twin, and their fills.
- **`UtilsPluginPrimitiveTest`:** the failures of every primitive, which leave their arguments alone, CompiledMethods refused where objects of bytes are taken (from 1.4), and the forwarders.

Measured on Linux x86-64:

- **With the plugin**, on Pharo 12, 13, 14 and 15: 89 tests pass.
- **Without it** (a VM built without the plugin), on Pharo 12 and 15: the 88 tests of version 1.3 pass, of which the 50 of the plugin skip; `testCompiledMethodsAreNotBytes`, of the plugin too, skips with them, and on a plugin older than 1.4.
- **A longer differential run:** 8,000,000 fma cases, 240,000 curve rounds and 800,000 splits, with no difference.

### CI and WebAssembly

**CI:** each native job of `build.yml` (Linux, macOS, Windows) runs `plugins/UtilsPlugin/tests/ci-load.st` on the VMMaker image with the VM of its zip, and greps `UtilsPlugin native 1 ok`. The probe compiles its own primitive methods and checks known answers of the primitives, Knuth's check, the outputs of SplitMix64, a padded integer, five printed Floats (a tie and the smallest subnormal among them) and three numbers read. The job also requires Ryu's licences in the zip.

**The overrides** (`VMPrimitiveOverridesTest` of the submodule's `VM-Plugins-Primitives-Overrides-Tests`) compare each override with Pharo's own code (`VMPrimitiveOverrides hidden: true`): 4,272 Floats (both signs of zeros, infinities, NaN, the bounds, every seventh power of two and its neighbours, a tie, i / 7.0, i / 1000, i × 10^15, 300 random bit patterns) printed in 12 ways (`printString`, `printOn:`, `printOn:base:` and its answer, `displayString`, `storeString`, `printString: 10`, `printStringBase: 16`, `printPaddedWith:to:`, an Array, the inexact policy, `absPrintExactlyOn:base:` in bases 10 and 2), of which 4,266 by the primitive; and 5,443 strings (the grammar's cases, the printStrings of those Floats, Integers of every size, and the decimals near 150 ties: their exact middle, cut, extended, and with an exponent) read by 16 readers (`Number readFrom:` of a stream and of a string, `asNumber`, the `ifFail:` forms, `Integer readFrom:` and `readFrom:base: 16`, `NumberParser parse:onError:`, `on:` with `nextNumber`, `nextIntegerBase:` and its `ifFail:`, `Float readFrom:`, a stream in the middle of a text, a stream with a shorter readLimit, `isNumber:`), compared by the class and value of each answer, the bits of Floats, the class of errors, and where each stream is left and what it holds; of them 4,555 are read by the primitive. The literals of the compiler, and the setting maxExponent at 3, too. `testPrimitiveErrorCodes` runs the two primitives through methods compiled for any receiver and checks the codes of their failures, and that a failure leaves the stream where it was. `VMPrimitiveOverridesSHA256Test` compares the overrides of `SHA256` with Pharo's code on 1,101 random messages of 0 to 1,100 bytes, each hashed in one of 9 ways (`hashMessage:` of a ByteArray and of a ByteString, `hashStream:` of ReadStreams on both, of a stream advanced by a third, of a range `on:from:to:`, of a read-only ByteArray, of a ReadWriteStream and of a ZnBufferedReadStream), by the digest, where the stream is left, and the registers and `totals` of the SHA256 after it; 38 inputs that Pharo's code refuses or reads otherwise (buffers of 63 and 65 bytes, a String or an Array as a buffer, ranges past the end or empty, streams on Arrays, WideStrings and Symbols, nil, readLimits that are Floats or ScaledDecimals and Float positions, which Pharo's loop reads, positions that are not numbers, read-only streams, a read-only register or SHA256), compared also by the class and the text of the error; NIST's vectors of SHA-256 (as in the C tests) and RFC 4231's of HMAC-SHA256 (test cases 1 to 4, 6 and 7), and 64 HMACs of random keys of 0 to 200 bytes and messages, both ways; 3 MB hashed whole and block by block, a million `a` and a million zeros, against hashlib's digests; registers that Pharo's code does not make (halves out of 0..16rFFFF, one register in two variables), which Pharo's code computes otherwise; the failure codes of `primitive_sha256`, a CompiledMethod as bytes among them; and that a subclass of SHA256 or of ReadStream, and `hidden: true`, take Pharo's code. Mutations of the overrides that it catches: the stream not left at its end, a register not loaded, the bit length one block short, the exact-class guard of SHA256 or of ReadStream dropped, `totals` not cleared, the registers loaded in reverse order, `hidden` ignored, the SmallInteger test of the readLimit or of the position, the test of a read-only stream, a register loaded low half first (a read-only register then refuses another field than in Pharo's `+=`), `hasSHA256` or `plugin:` not asking the VM again when a cache filled by an older version of the package lacks the answer, the range test of the halves of the registers (either bound) and the test of shared registers (or only of neighbours). Three survive and are equivalent: hashing every whole block by the primitive and passing an empty last buffer to Pharo's padding gives the same blocks; a buffer of 65 bytes, of which Pharo's code reads 64; and dropping the test of an empty range, which the primitive then refuses. `VMPrimitiveOverridesTest>>#testPluginsCachedByAnOlderPackage` fills the cache as an older version of the package did (without the newer keys) and checks that the checks and SHA256 still answer. The 18 tests of `VMPrimitiveOverridesTest` and the 8 of `VMPrimitiveOverridesSHA256Test` pass on Pharo 12, 13, 14 and 15 natively and on Pharo 15 in the node VM; with a UtilsPlugin 1.2, the 5 of version 1.3 skip, and with a 1.3, 7 of the 8 of SHA-256 (the vectors run on Pharo's code). Pharo's own suites that print and read numbers (Kernel-Tests, NumberParser-Tests, STON-Tests, Collections-Strings-Tests, OpalCompiler-Tests, AST-Core-Tests and others: 10,600 to 12,874 tests) give the same results with and without the package, natively on Pharo 12 to 15 and in the node VM on Pharo 15, but for `OCTargetCompilerTest>>#testModifiedReturnFromClass`, which fails or passes by the order of the tests with or without the package (it fails when it runs alone, in both).

Pharo's suites around SHA256 and the streams (System-Hashing-Tests with SHA256Test, MD5Test, SHA1Test and BitRegisterTest, Collections-Streams-Tests, Zinc-Character-Encoding-Tests, Zinc-Resource-Meta-Tests, Network-Tests: 435 to 450 tests) give the same results with and without the package natively on Pharo 12 to 15, and the first three in the node VM on Pharo 15 (Network-Tests open a socket, which the node VM does not have).

**The lookups** (`VMPrimitiveOverridesLookupTest`, 35 tests) compare `canUnderstand:`, `respondsTo:` and `allImplementorsOf:` with Pharo's code: every 23rd behavior of the image (971 in Pharo 15 with the package), 9 kernel classes and metaclasses and 20 classes with Traits, with a quarter of 531 selectors of 13 classes and their metaclasses, selectors that no class has, and five of each behavior's own (135,544 comparisons in Pharo 15, 135,052 of them answered by the primitive; the test requires more than 10,000); 16 kinds of objects with 8 selectors for `respondsTo:`; the implementors of a quarter of those selectors (133 in Pharo 15), four common ones, an absent one and three non-Symbols, the methods compared by identity and order; dictionaries made for each rule: a nil `methodDict`, a `Dictionary` as `methodDict`, a key after a nil (out of its place: absent), a key with a nil value, a full table (Pharo's error), a key made a forwarder by `becomeForward:` (the primitive answers nil, Pharo's code true), immediate and unhashed selectors; class sides that override `compiledMethodAt:ifPresent:`, `withAllSuperclassesDo:`, `methodDict`, `superclass`, `classAndMethodFor:do:ifAbsent:` or `includesSelector:` (the class, a subclass, the metaclass, their instances behind `respondsTo:`, the implementors); a class side that overrides `canUnderstand:` (kept); superclasses that are an Array of 3 slots, a Point, an Object; a chain of 200 subclasses and 100 classes with superclasses of their own (the set of the call grows); a metaclass whose key `includesSelector:` has a nil method, and one whose `methodDict` is nil; non-behaviors among the elements (asked), an Array instead of an OrderedCollection; checks that name another method, for each message of the behaviors, of the dictionaries and of the selector (0 for those of `Behavior` and `MethodDictionary`, nil for the selector's, 1 and an index with another anchor); `Behavior>>#superclass`, `#includesSelector:`, `#>>`, `MethodDictionary>>#scanFor:` and `#at:ifAbsent:` replaced by copies after the load (the primitives answer 0, the checks are dropped, and come back with the method), and `MethodDictionary>>#scanFor:`, `Behavior>>#superclass`, `#includesSelector:`, `#classAndMethodFor:do:ifAbsent:` and `Dictionary>>#at:` (these two with blocks) recompiled from their source (`recompile:`, silent) and replaced by copies (taken again by `verifyLookup` and by `startUp:`, the primitives answering with the new checks), and changed to other code (not taken); `OrderedCollection>>#select:thenCollect:` recompiled (taken again, also by an announcement); `MethodDictionary>>#scanFor:` changed to other code and `Object>>#findElementOrNil:` added (announced in a class that the lookups go through: the checks are dropped before any call; a method of that selector removed from another class verifies nothing), or the image started; a selector whose class overrides `basicIdentityHash`; class sides of `includesSelector:`, `>>` and `compiledMethodAt:` that log, signal errors, add `lkFoo` to the element after them or remove it from the one before (7 cases: the same methods, log and first error as Pharo's code); environments of 4 to 100 behaviors (`allBehaviors` sent once); chains of 30 to 70 subclasses (1 beyond 64 levels, kept, and read again once the chain is shorter); the lookups kept from call to call after another method for a key, a key removed, a key added below, another superclass, another `methodDict`, a garbage collection; failed lookups kept and seen to hold no more (a class side's `superclass` removed, a nil `methodDict` replaced, a key's nil method restored, a superclass set on a class without one); nil as the receiver (Pharo's code does not understand `classAndMethodFor:do:ifAbsent:`); `OrderedCollection>>#select:thenCollect:` replaced by a copy that logs and by one that answers an Array (the log and the class of the answer are Pharo's); the dictionaries of `Behavior`, `Object`, `Collection`, `HashedCollection`, `ProtoObject`, `Class` and `ClassDescription` made forwarders, and a forwarder key at the anchor (nil, never 0: the checks are kept); a nil `ImplementorsMinimum`, and the one assignment of it in `updateLookup`; class sides of 8 keys with `superclass` or `includesSelector:` one slot after its place (the VM's linear search finds it), the same key twice, and of 32 keys; the behaviors kept after the answer 1 (a class and its subclass, then up to 4 more classes, taking turns, and a class whose hash gives the slot of one of them, kept after it), and forgotten by `updateLookup` and by an announcement; classes whose class side overrides `basicIdentityHash` to answer nil or to raise an error, kept or not, while two behaviors are kept (the answers of `canUnderstand:` and `respondsTo:` are Pharo's, and `basicIdentityHash` is not sent); `ProtoObject`, classes whose superclass was set to nil and one whose class side overrides `superclass` too (`lookupRoot` on Cog, kept through announcements, `classRemoved:` and other kept behaviors); a kept class removed from the system (no longer held) and a dropped one in the slots (collected); methods compiled twice from the same source, with nested blocks and a clean block, into a class of the system and into an anonymous class, against 9 sources that differ in a block, a nested block, a literal of a block or of a clean block, or out of the blocks, and pragmas (the same code); each of the 16 methods of the checks and the loop recompiled with `recompile:`; `lookupChecks` with `hidden:`, and set again by `startUp:`; and the failure codes, among them a class of dictionaries that is a byte class (which crashed both primitives before they checked the format). The 35 tests pass on Pharo 12, 13, 14 and 15 natively and on Pharo 15 in the node VM, and so do the 122 of `VM-Plugins-Primitives-Overrides-Tests` with every override of the submodule loaded (in the node VM `VMPrimitiveOverridesGcdTest>>#testSmallPathsSpeed`, for 64-bit Cog only, skips); with a UtilsPlugin 1.3 and a LargeIntegers plugin without `primDigitGcd`, the 17 of the lookups that need version 1.4 skip, with 7 of SHA-256 and 7 of `gcd:` (31 of 111). Mutations that the tests catch, one at a time, in C: the selector's lookup not made (2 tests fail), the format of the dictionaries' class not checked (1), nor the shape of a dictionary (1), `primitive_implementors` not stopping at the first element it does not read (4), no anchor (3), the failed lookups kept used without their levels compared (4), the probe that failed not kept (3), the start index ignored (5), the set not emptied from call to call (the VM hangs), the end of a chain at a nil superclass not compared (1), a failure of the dictionaries' checks answered nil instead of 0 (2), the last level's `methodDict` slot not compared (2), a kept path not compared at all (4), its found methods (3), its tallies (2), its superclass links (2), its other `methodDict` slots (1), the kept lookups not forgotten for other checks (4), a nil receiver read as a chain without dictionaries (1), a forwarded dictionary on the lookups of the checks taken as a failure (1; in `primitive_implementors` 1), a forwarder key so (1), no linear search of small dictionaries (2), a linear search that stops at a nil key (1) or takes the last of two equal keys (1), the answer 1 given as nil (8), a lookup of more than 64 levels not kept (1); in Smalltalk, `lookupFailed:` doing nothing (1), the announcements ignored (2), `allBehaviors` sent twice (2), `lookupHolds:` always true (1), the asked elements selected without asking (9), the primitive not called again after an asked element (1), no `implementorsMinimum` (1), no selector checks (3), `lookupChecksFor:` that ignores the kept behavior (1), announcements verified for every class (1), an announcement that keeps the kept behavior (1), the loop run whatever `select:thenCollect:` is (1), a nil `ImplementorsMinimum` compared (1), `ImplementorsMinimum` set to nil first (1), `updateLookup` keeping the kept behavior (1), `canUnderstand:` answering the primitive's 1 (7), the answer 1 not kept (1), the kept behaviors all in one slot (1), the slots or the first kept behavior ignored by `lookupChecksFor:` (1 each), its slot computed with another mask than `lookupFallbackSlotOf:` (1), `updateLookup` keeping the slots or the first kept behavior (1 each), an announcement keeping the slots (1), `verifyLookup` taking no method of the same code (1), `lookupChecks:sameAs:` always false (1), `lookupMethod:sameAs:` without the comparison of the code (2), the announced change of `select:thenCollect:` not verified (1); and, for the version with 1,024 slots (each caught on Cog or in node, or both): `basicIdentityHash` sent to the behavior by `behaviorHashOf:`, by `lookupChecksFor:` or by `lookupAnswer:for:checks:` (1 each), `lookupChecksFor:` or `lookupFallbackSlotOf:` with the mask 63 (3 each), `lookupChecksFor:` that looks only at the slot of the hash (1 or 2) or ignores the slots (3), `lookupAnswer:for:checks:` that puts a behavior only into the slot of its hash (1 or 2), no `lookupRoot` on Cog (1), an announcement or `classRemoved:` that forgets it (1 each), `lookupFallbacks` that answers it (4), `classRemoved:` that forgets nothing and no subscription to `ClassRemoved` (1 each, in node, where the first kept behavior is in `LookupFallback`), `updateLookup` keeping the slots (2 or 3), an announcement keeping them (2), blocks among the literals compared by identity (2), clean blocks so (1, Pharo 14 and later), the bytecodes not compared (1), nor the literals of blocks (1), nor the variables of clean blocks (1), a class binding that is not an Association not compared (1), the properties compared as `CompiledCode>>#=` compares them (1), `verifyLookup` without methods of the same code (1), `lookupChecks:sameAs:` always false (1), the announced change of `select:thenCollect:` not verified (1). Pharo's own suites that ask these questions (Calypso-SystemQueries-Tests, Collections-Tests, Coverage-Tests, Debugger-Model-Tests, Fuel-Core-Tests, Kernel-CodeModel-Tests, Kernel-Tests, Monticello-Tests, Refactoring-Core-Tests, Reflectivity-Tests, Rubric-Tests, Shift-ClassBuilder-Tests, System-Support-Tests, Traits-Tests and others: 4,574 to 4,803 tests) give the same results with and without the package, natively on Pharo 12 to 15 and in the node VM on Pharo 15, but for tests of Monticello and Reflectivity that fail or pass from one run to the next without the package too (in Pharo 12 `LinkInstallerTest`, and `MCWorkingCopyTest>>#testNaming`, which fails at its first run in an image with or without the package; `MCStWriterTest`, `MCWorkingCopyTest` and `MCPackageTest>>#testUnload` and `#testUnloadWithAdditionalTracking`, which fail alone in no run and in some runs of Monticello-Tests: 6 of 14 with the package, 1 of 8 without it in Pharo 15; with both overrides made to compute the primitive's answer and Pharo's at every call and to answer Pharo's, the primitives' answers were Pharo's at every call and `testUnloadWithAdditionalTracking` still failed in 1 run of 6).

**The splitting** (`VMPrimitiveOverridesSubstringsTest`, 11 tests) compares `substrings:` and `substrings` with Pharo's code on 303 receivers (ByteStrings and ByteSymbols: random ones of 0 to 40 characters drawn from separators, letters, NUL, DEL and characters from 128 to 255, edge cases, 1,000 and 2,001 characters; 20 instances of a subclass of ByteString; WideStrings and a WideSymbol) by 28 separators (ByteStrings with repeated characters, NUL and characters above 127, the empty one, ByteSymbols, CharacterSets: `CSSeparators`, made from strings, empty, all 256; and those of Pharo's code: WideStrings, a WideCharacterSet, a subclass of CharacterSet whose `includes:` is not its map, Arrays, a Set, an Interval, a ByteArray, a Character, nil), and 300 random strings and their Symbols by random ByteStrings, ByteSymbols, CharacterSets and Sets of their characters: the class of the answer, each piece, its class and whether it is the receiver, or the class of the error, with `strtokSetSize` 3 (Cog's) and 1 (the interpreter's) on every VM. It also checks CharacterSets changed between two splits; a set changed every millisecond by a process of a higher priority during 400 ms of splits (no error, each answer one of Pharo's two, the kept bytes those of the kept copy: the version with one kept set failed it in each of 4 runs); the kept maps (a map seen for the first time answers nil, then its bytes, for the set and for a new set with the same characters; two sets in turn keep theirs; ten sets in turn give Pharo's answers and fill the 8 slots; the count of misses and the lookups of every 16th call above 8; the bytes come from the copy); that two sets in turn, six sets in turn and a new `CharacterSet separators` per line are not slower than Pharo's code, and twelve sets in turn at most 1.2 times (the version with one kept set took 6.9 times Pharo's time); that an empty receiver answers a new empty Array on both paths; and that `hidden: true` runs Pharo's code (which keeps no map). Mutations caught (27 tried, a test fails for 24): ByteArray separators taken (1 test fails), the kept map not compared for the same set (2), `inclusive: true` (2), the bytes of the set off by one (7), the receiver's class not checked (2, by the subclass of ByteString), the pieces of a Symbol made Symbols (3), the answer an OrderedCollection (7), Array separators taken (1), `usesStrtok` true when hidden (1), the receiver answered for one piece equal to it (3), `usesStrtok` and `strtokSetSize` not read (1), `isKindOf: CharacterSet` instead of the class (1, by the subclass), the bytes read from the set's map instead of the copy (2), the map itself kept instead of a copy (2), one slot instead of 8 (4), the bytes read at the first sight of a map (1), no lookup by an equal map (2), `strtokSetSize` 1 when hidden (2), the bytes not kept (2), the empty receiver answered by a literal (1), the empty Array answered for every receiver class (1), misses not counted (2), lookups never skipped (2), misses not cleared by an equal map (2); three survive, and are equivalent: WideString separators taken (the primitive refuses objects of words, and Pharo's code runs), `strtokSetSize` not read and the scan of the slots past the first empty one (only the speed changes). Pharo's suites around strings (Collections-Strings-Tests, Collections-Sequenceable-Tests, Collections-Unordered-Tests, Collections-Abstract-Tests, Kernel-Tests, Text-Tests, Monticello-Tests, Ring-Definitions-Core-Tests, Microdown-Tests: 6,236 tests) give the same results with and without the package on Pharo 15, natively and in the node VM, but for the tests of Monticello that fail or pass from one run to the next without it too (`MCPackageTest>>#testUnload` and `#testUnloadWithAdditionalTracking`, `MCStWriterTest>>#testMethodDefinition`, `MCWorkingCopyTest>>#testSimpleMerge`, `#testRepeatedMerge` and `#testSnapshotAndLoad`, each failing in some runs only; with the version of 8 kept maps the native results are the same and in node `MCChangeNotificationTest>>#testExtensionMethodModified` failed once without the package; with 4 kept maps, natively `testRepeatedMerge` failed once without the package, in node `testUnloadWithAdditionalTracking` once with it, and in 3 more runs of Monticello-Tests each way in node `testMethodDefinition` once without and `testSnapshotAndLoad` once with it; before: natively 1 of 5 runs of Monticello-Tests without the package, 0 of 4 with it, 2 of 4 with the version before the last; in node, where `MCSmalltalkhubRepositoryTest>>#testVersionFromFileNamed` fails in every run, 0 of 5 without, 1 of 4 with it) and Microdown's tests of HTTP resources (no network).

**Lane 73-utils** of `make wasm-check` (see `docs/WebAssembly.md`) runs the same probe on the node VM, loads the package, and runs the suite in the node VM and in `pharo-web` (89 tests, none skipped).

## Speed

Measured on Cog (Pharo 12, Linux x86-64, an Intel Xeon Gold 6238R), the best of 3 runs:

| Operation | Plugin | Smalltalk twin | Pharo |
|---|---:|---:|---:|
| `1.1 times: x plus: 0.3` | 0.063 µs | 5.8 µs | 0.013 µs (`1.1 * x + 0.3`, two roundings) |
| `aKnuthRandom next` | 0.087 µs | 0.85 µs | 1.37 µs (`Random next`) |
| `aSplitMix64 next` | 0.063 µs | 1.47 µs | 1.35 µs (`Random next`) |
| `aSplitMix64 nextInteger64` | 0.082 µs | 1.33 µs | – |
| `aSplitMix64 fill:` a DoubleWordArray of 1000 | 1.47 µs | 1313 µs | – |
| split 100 KB of lorem ipsum by spaces | 0.97 ms | 5.8 ms | 7.5 ms (`substrings: ' '`) |
| `bezierPointsAt:` 8 points at 1001 parameters | 0.12 ms | 174 ms | – |

Printing 100,000 SmallIntegers, Pharo 15, Pharo's code → the overrides on version 1.2, the median of 7 runs:

| Operation | Cog | WebAssembly (node) |
|---|---:|---:|
| `printString` | 23 → 13 ms | 100 → 26 ms |
| `printStringBase: 16` | 28 → 11 ms | 127 → 23 ms |
| `printStringBase: 10 nDigits: 8` | 27 → 13 ms | 111 → 27 ms |
| `printOn:` into one stream | 37 → 23 ms | 117 → 54 ms |

Printing and reading 100,000 numbers, Pharo 15, Pharo's code → the overrides on version 1.3, the median of 7 runs:

| Operation | Cog | WebAssembly (node) |
|---|---:|---:|
| Float `printString` of `i / 7.0` | 153 → 16 ms (9.6x) | 758 → 45 ms (17x) |
| Float `printString` of random bit patterns | 4230 → 19 ms | 7204 → 50 ms |
| the same as `streamContents:` and `printOn:` (the hook at `printOn:base:` alone) | 160 → 38 ms | 760 → 111 ms |
| `printString` with the hook at `absPrintExactlyOn:base:` alone | 163 → 56 ms | 789 → 185 ms |
| Float `printOn:` into one stream | 150 → 32 ms | 686 → 88 ms |
| Float `storeString` | 158 → 39 ms | 734 → 113 ms |
| `asNumber` of Float printStrings | 189 → 21 ms (9x) | 826 → 48 ms (17x) |
| `Number readFrom:` of Float printStrings | 189 → 19 ms | 820 → 43 ms |
| `asNumber` of Integer printStrings (up to 40 bits) | 60 → 18 ms | 259 → 43 ms |
| `Integer readFrom:` of Integer printStrings | 55 → 17 ms | 235 → 42 ms |
| `NumberParser parse:onError:` over a text of 100,000 tokens (75% numbers) | 101 → 32 ms | 448 → 99 ms |

Hashing with SHA-256, Pharo 15, Pharo's code → the overrides on version 1.4, the median of 7 runs (of 7 loops of 100 or 1,000 calls for the overrides in node, whose clock ticks in whole ms):

| Operation | Cog | WebAssembly (node) |
|---|---:|---:|
| `SHA256 hashMessage:` of 20,000 bytes (the workloads sha256 and Hsha256 of the ranking of primitives) | 17.0 → 0.106 ms (160x) | 90 → 0.17 ms (530x) |
| `SHA256 hashMessage:` of 1,000,000 bytes | 845 → 5.3 ms | 4463 → 8 ms |
| `SHA256 new hashStream:` of a `ZnBufferedReadStream` of 20,000 bytes (block by block, through the registers) | 17.0 → 0.32 ms | 89 → 1.1 ms |
| HMAC-SHA256 of 20,000 bytes | 17.2 → 0.12 ms | 90 → 0.21 ms |
| `SHA256 hashMessage:` of 32 bytes | 57 → 4.7 µs | 298 → 14 µs |
| HMAC-SHA256 of 32 bytes, one key | 224 → 12.5 µs | 1182 → 41 µs |

The C function alone hashes 20,000 bytes in 0.087 ms natively and 0.096 ms in node (the ranking's C benchmark); the rest is the copy of the last block, Pharo's padding and `finalHash`, which makes a LargePositiveInteger of the 8 registers. Block by block, each block also makes a ByteArray in Pharo's loop and goes through the registers.

The hooks were chosen by these rows: answering the String from `Number>>#printStringBase:` is twice as fast as putting it on a stream from `printOn:base:`, and 2.5 to 4 times as fast as a hook at `absPrintExactlyOn:base:` alone; reading before a NumberParser is made takes a quarter off `asNumber` (57 → 43 ms for Integers, 60 → 48 ms for Floats, in node). The rest is Smalltalk: the stream or the String of `printString` and the sends of Pharo's methods. Pharo's code is slowest on large and small exponents (random bit patterns: 42 µs a Float on Cog), where its exact integers are long.

Splitting with `String>>#substrings:`, Pharo 15, the image with the overrides of the submodule before this one → with it, the images one after the other, the median of 7 runs natively and of 5 in node:

| Operation | Cog | WebAssembly (node) |
|---|---:|---:|
| csv: 2,000 lines of 3 fields split by `substrings: ','`, the first read by `asNumber` | 5.0 → 2.6 ms (1.92x) | 13.3 → 6.8 ms (1.94x) |
| `substrings: ','` of 2,000 lines of 4 fields | 4.9 → 2.4 ms (2.0x) | 13.4 → 7.1 ms (1.88x) |
| `substrings` (a CharacterSet) of 2,000 lines of 6 words | 2.2 → 1.4 ms (1.63x) | 9.8 → 3.7 ms (2.65x) |
| `substrings` of 2,000 time stamps | 2.2 → 1.6 ms (1.38x) | 8.8 → 4.4 ms (1.99x) |
| `substrings: ','` of a line of 2,000 fields | 1.08 → 0.43 ms (2.5x) | 2.6 → 1.0 ms (2.6x) |
| 2,000 `'ab' substrings: ','` | 0.67 → 0.35 ms | 2.0 → 0.89 ms |
| 2,000 lines of 3 words split by two CharacterSets in turn | 2.00 → 1.54 ms (1.30x) | 8.3 → 4.5 ms (1.87x) |
| 2,000 lines split by `CharacterSet separators`, a new set per line | 4.0 → 3.2 ms (1.22x) | 15.6 → 10.3 ms (1.52x) |
| 2,000 lines split by `substrings`, each word by `substrings: (CharacterSet with: $=)` | 5.7 → 5.4 ms (1.06x) | 23.2 → 15.8 ms (1.47x) |
| 2,000 lines split by 6 new CharacterSets in turn | 1.96 → 1.89 ms (1.04x) | 8.2 → 5.5 ms (1.50x) |
| 2,000 lines split by 12 new CharacterSets in turn | 1.96 → 1.92 ms (1.02x) | 8.2 → 6.6 ms (1.25x) |
| 2,000 `'ab c'` split by 12 new CharacterSets in turn | 0.65 → 1.01 ms (0.64x) | 2.7 → 3.4 ms (0.80x) |
| `substrings` of 2,000 strings of 0 to 2 characters (`'a'`, `'ab'`, `' a'`, `''`) | 0.439 → 0.459 ms | 1.69 → 1.38 ms |
| 2,000 `'' substrings: ','` | 0.25 → 0.13 ms | 1.0 → 0.53 ms |
| `substrings: ','` of 2,000 WideStrings (Pharo's code) | 2.59 → 2.64 ms | 9.4 → 9.4 ms |
| `substrings: #( $, )` of 2,000 lines (Pharo's code) | 2.06 → 2.16 ms | 7.6 → 7.7 ms |

In the workload csv of the profiles (`String>>#substrings:` was 36% of it) the time goes from 5.16 to 2.65 ms natively (1.95x) and from 13.2 to 6.9 ms in node (1.92x); the 25 other workloads of the profiles move within the noise of runs of two images (in time, natively from +7.2% for critics, +4.7% for bezier and +3.1% for printNested to -2.2% for permut, in node from +1.7% for md5 to -8% for critics; in 6 more runs of 2 s each of the five that had moved most natively, critics, bezier, printNested, strBuild and microdown -1.7% to -0.1%; none of these calls `substrings:`; format formats the two methods the package adds to String). In one image, per call, Pharo's code (a copy of it) → the override, on Cog: `'ab' substrings: #( $, )` 242 → 261 ns, a Set of `$,` 496 → 515, `'a'` and `'a '` by a new `CharacterSet separators` (left to Pharo's code) 178 → 208 and 198 → 224, `'a b'` 275 → 291, a line of 10 characters by `#( $, )` 636 → 650, a WideString 720 → 721: the comparisons of classes cost 15 to 30 ns, 1 to 17% of these short calls; `''` by a CharacterSet 103 → 45 ns, by `','` 104 → 42. In node: 2,041 → 2,157 ns, 3,738 → 3,850, 1,563 → 1,727 and 1,829 → 1,739 (the CharacterSet path, from 1 character), `'a b'` 2,436 → 1,842, the line 5,500 → 5,643, the WideString 5,643 → 5,714 (1 to 10%). Without the plugin the primitive's call, had it been made, would have cost 4 to 19% (`usesStrtok` prevents it).

Method lookups, Pharo 15, Pharo's code (`hidden: true`) → the overrides on version 1.4, the median of 7 runs (of two to four runs each):

| Operation | Cog | WebAssembly (node) |
|---|---:|---:|
| `respondsTo: #foo` and `canUnderstand: #printOn:` of the 21,961 subclasses of Object | 72 → 39 ms (1.85x) | 183 → 72.5 ms (2.5x) |
| `allImplementorsOf: #printOn:` (518 of 22,304 behaviors) | 6.3 → 2.6 ms (2.4x) | 15.7 → 3.4 ms (4.6x) |
| `allImplementorsOf:` of `#printOn:`, `#initialize`, `#=` and `#ifEmpty:` | 27 → 11.5 ms (2.35x) | 65 → 17.5 ms (3.7x) |
| the same, with a class side of `Morph` that overrides `includesSelector:` (its 337 classes asked) | 27.4 → 13.8 ms | 60 → 20.5 ms |
| 2,000 `addDays:` and Date subtractions (`Timespan>>#-` asks `respondsTo: #asDateAndTime`) | 2.5 → 2.25 ms | 7.9 → 6.45 ms (1.22x) |
| 100,000 `respondsTo: #asDateAndTime` of SmallIntegers | 61 → 29.5 ms (2.1x) | 294 → 56.5 ms (5.2x) |
| 100,000 `OrderedCollection canUnderstand: #printOn:` | 37 → 20.8 ms | 125 → 43.8 ms |
| 100,000 `OrderedCollection canUnderstand: #add:` | 18.6 → 15.4 ms | 59 → 35.3 ms |
| 100,000 `OrderedCollection includesSelector: #add:` (not overridden) | 4.5 → 4.6 ms | 19.6 → 19.6 ms |

The checks of the selector's class (`basicIdentityHash`) and of `basicAt:` cost about 30 ns a call of `primitive_canunderstand` on Cog (`canUnderstand: #add:` 11.3 ms per 100,000 without them): they lengthen the kept lookups compared at each call from 11 classes to 21.

When a method of the checks changes, they are dropped, and both overrides cost one send more than Pharo's code: after `Behavior compile:` of the source of `#superclass`, 100,000 `canUnderstand: #add:` 18.5 → 18.5 ms on Cog, 57 → 56 ms in node (instead of 48 and 109 ms when the primitive looked the checks up at every call), and after that of `#includesSelector:`, `allImplementorsOf: #printOn:` 6.7 → 6.7 ms on Cog, 13.1 → 12.7 ms in node (they were 6 → 10 ms and 12 → 18 ms). On a VM whose UtilsPlugin is 1.3 the overrides run Pharo's code after that one send: 100,000 `canUnderstand: #add:` 18.2 → 18.9 ms on Cog, 55 → 56 ms in node. For `canUnderstand:` on a class whose class side overrides `superclass` or `methodDict`, the primitive answers 1 from a kept lookup that fails, and the class is kept: its next calls run Pharo's code after one send. 100,000 `canUnderstand: #printOn:` of a direct subclass of Object 27.6 → 27.5 ms on Cog, 92 → 91.5 ms in node (they were 27 → 32.7 and 89.5 → 98.5 ms when every call called the primitive); a chain of 8 such classes, `canUnderstand: #add:`, 124 → 124 ms on Cog, 390 → 390 ms in node; a class whose metaclass chain is 66 long (beyond the 64 levels kept), 10,000 calls, 156.7 → 156.4 ms on Cog, 224 → 224 ms in node (they were 151 → 169 and 226 → 254 ms, the primitive walking 64 levels at each call). Below 12 behaviors `allImplementorsOf:` runs Pharo's expression after the guard and one send: 1,000 calls on 2 classes and their metaclasses 0.426 → 0.430 ms on Cog, 1.705 → 1.736 ms in node (+0.9% and +1.8%; through `implementorsOf:in:checks:` they were +3.3% and +4.7%); from 12 to 47 behaviors on Cog, `implementorsOf:in:checks:` runs it after two more sends: 16 behaviors 1.37 → 1.40 ms, 32 behaviors 2.57 → 2.63 ms (+2.3%). From the minimum up the primitive is faster: 48 behaviors 3.93 → 3.54 ms on Cog, 16 behaviors 5.10 → 3.87 ms in node (12 behaviors 3.87 → 3.54 ms, 8 behaviors 2.62 → 3.13 ms through the primitive: the minimum in node is 12). The search of small dictionaries from their first key to their last, as the VM searches them, reads each key once for all the selectors of the checks: with one search per selector, 1,000 `allImplementorsOf:` on 48 behaviors measured 4.14 ms on Cog, 3.41 ms with the search from the hash, 3.58 ms with one search for all. A method compiled in a class that the lookups of the checks do not go through costs no verification: 20 compiles of `at:` in a new class 19.5 → 19.6 ms on Cog, 33.7 → 34.1 ms in node (they were +1.9% and +3.6%). An immediate selector costs the guard: 100,000 `canUnderstand: 42` about 4% more on Cog and 3% more in node (342 → 354 ms). A chain of 40 subclasses, whose lookups are 46 classes long, is read by the primitive (it keeps up to 64): 10,000 `canUnderstand: #yourself` 110 → 9.8 ms on Cog, 234 → 17 ms in node (it answered nil from 28 levels, at 32).

The dates are bounded by the share of `respondsTo:` in them (about 30%). Most of the time of `allImplementorsOf:` was the send of `includesSelector:` to each of 22,304 behaviors, each a different receiver class, so a miss of the method cache: a primitive behind `includesSelector:` alone measured 11.8 → 10.1 ms in node and 6.3 → 5.7 ms on Cog (and slower than Pharo for one class asked 100,000 times: 4.8 → 9.8 ms on Cog, 20.8 → 22.0 ms in node), the slot read in Smalltalk 11.8 → 9.8 ms. The checks cost little because each metaclass is looked up once per call of `primitive_implementors`, and once per change for `primitive_canunderstand`, which keeps its lookups: looking them up again at every call measured 420 ns a call on Cog (`OrderedCollection canUnderstand: #add:` 17 → 42 ms per 100,000), slower than Pharo's code.

Notes on the table:

- **The twins of fma and of the Bézier scheme are slow:** they compute every fma exactly, with Fractions, so that they answer the plugin's bits.
- **Knuth's generator is faster than Pharo's `Random`**, through the plugin or not: it makes fractions in batches of 1009.
- **SplitMix64 through the plugin is 21 times as fast as `Random`**; its twin computes with LargeIntegers, as fast as `Random`. `nextInteger64` makes a LargePositiveInteger for 15 outputs in 16; `fill:` makes none.

## Changes from pharo-10

The pharo-10 plugin was hand-written C in `extracted/plugins/UtilsPlugin`. What changed:

- **Arguments are checked.** Every primitive validates its arguments and fails with a code instead of reading or writing out of bounds.
- **`primitive_strtok_r`:**
  - It no longer appends an empty string when the result has a single piece: `'abc'` answered `#('abc' '')`.
  - That code had also written past its buffer for one-character strings.
  - NUL is an ordinary character.
  - It no longer reads one byte past the receiver, does not use `strtok_r` (absent from MSVC), and allocates no C memory.
- **`primitive_decasteljau`** reads every control point before it stores anything, accepts SmallInteger coordinates and parameters, and checks the sizes.
- **`primitive_randomknuth_start`** resets the cursor, so a generator seeded again starts its stream over; it used to answer stale fractions of the old buffer.
- **`primitive_randomknuth_init`** seeds the new state with 314159, as Knuth's code does for an unseeded generator.
- **Knuth's code** is included unchanged, as his notice asks ("AS LONG AS YOU MAKE ABSOLUTELY NO CHANGES"), instead of a modified copy.
- **Not ported:**
  - the old in-VM timsort and merge sort (`primitive_timsort`), which the TimSortPlugin replaces (`docs/TimSort.md`);
  - `primitive_sqInt` and `primitive_sqObjectInt`;
  - the other plugins of that branch (Lua, Cairo, TreeSitter, Wolfram, Chicken Scheme, DateTimeFormatter).

The companion repository was rewritten around these four features: its old code for those other plugins was removed.

## Licences

The plugin and the Smalltalk code are under the MIT licence of this repository and of vm-plugins-primitives.st. `src/ryu` (unchanged) and `src/engine/upRyu.c` (Ryu's `d2d`, changed as said there) are Ulf Adams's, under the Apache License 2.0 or the Boost Software License 1.0, at your choice (`src/ryu/LICENSE-Apache2`, `src/ryu/LICENSE-Boost`; both go with the VMs). `src/knuth/rng-double.c` is D. E. Knuth's, in the public domain, "freely copyable AS LONG AS YOU MAKE ABSOLUTELY NO CHANGES": it is kept unchanged (the C tests check its SHA256), and the Smalltalk twin is a translation of it, checked against it bit for bit. `src/vigna/splitmix64.c` is Sebastiano Vigna's, who dedicated it to the public domain (its notice is kept in the file, which is unchanged: the C tests check its SHA256); the Smalltalk twin translates it too.

## Limitations

- **NaN payloads:** NaNs are compared as NaNs, since their bits depend on the platform (x86's default NaN is negative).
- **The reading of numbers refuses** subnormal results, Integers beyond SmallInteger, and scaled, radix and `_` forms: Pharo's code reads them, at its own speed. It reads only ByteStrings (and ReadStreams on them), not WideStrings.
- **The Smalltalk twins of fma and of the Bézier scheme** are exact but slow (Fractions): about 90 and 1500 times the plugin (see [Speed](#speed)).
- **One bulk primitive only:** `primitive_splitmix64_fill`; the other calls answer one fraction, one output or one fma.
- **The lookups trust what they checked:** they stand for Pharo's code where the lookups of the messages it sends reach the methods `Behavior`, `MethodDictionary` and `ByteSymbol` had when the package was loaded; a method changed after that drops the checks, and Pharo's code runs after one send until the method is back, a method of the same code takes its place (`verifyLookup`) or `VMPrimitiveOverrides resetLookup`. Beyond those messages, `Array>>#at:` (of the dictionary's array), `addLast:` of the answer and the blocks are taken as Pharo's. `primitive_canunderstand` would not see a key stored with `basicAt:put:` into a dictionary on a path it keeps, the tally and the array left as they were, nor a key there made a forwarder to another key, and the primitives read a superclass set by `basicSuperclass:` before the VM's method cache is flushed (Method lookup). They read the slots and headers of 64-bit or 32-bit Spur objects directly, and search small dictionaries as `methodDictLinearSearchLimit` 8 makes the VM search them (a VM started with another limit would differ on dictionaries out of order).
- **Residual costs:** the guard of each override (one send; 1 to 6% when the primitive cannot answer: a VM without version 1.4, an immediate selector: 300,000 `Object canUnderstand: 42` 72 ms on Cog where Pharo's code takes 52, 276 in node for 214), 2.3% on Cog for `allImplementorsOf:` on 12 to 47 behaviors, the test of the kept behaviors (`lookupChecksFor:`), and, from the second behavior kept after the answer 1 (a class side that overrides a message of the checks; on Cog from the first), the probe of the slots on every call (Pharo 15, 300,000 `Object canUnderstand: #yourself`: in node 113 ms with none kept, 138 with two, where Pharo's code takes 151; on Cog 48 and 54, for 53). The kept classes themselves cost Pharo's code plus the guard and the probe: on Cog 0 to 5% more than Pharo's code alone (2 classes in turns 172 ms for 175, 6 classes 543 for 518, two classes from the same slot 175 for 167), in node 1 to 15% (684 for 632, 1,786 for 1,604, 718 for 633). Such classes are rare: a stock Pharo 15 image has none of its 22,366 behaviors, the batteries image none of 24,148.
- **`substrings:` takes only exact classes:** a ByteString or a ByteSymbol split by a ByteString, a ByteSymbol or a CharacterSet; `findTokens:`, `substrings:` of WideStrings and separators of other classes (an Array or a Set of Characters) keep Pharo's code, which then pays the comparisons of classes: 15 to 30 ns on Cog, 1 to 17% of calls on strings of 1 to 15 characters, 1 to 10% in node; on Cog a CharacterSet splits strings of 1 or 2 characters with Pharo's code, after these comparisons, 13 to 17% slower than Pharo's code alone.
- **Not run yet:** macOS, Windows and Linux arm64 build the plugin in CI. Their first CI run is the first test there, but the code is portable C99, with no assembly or OS call.
