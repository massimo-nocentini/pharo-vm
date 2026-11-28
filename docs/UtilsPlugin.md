# UtilsPlugin

The UtilsPlugin gives the image five small numerical and textual features, written in C:

- the **fused multiply-add** of Floats, `x * y + z` with one rounding (C's `fma`);
- the **splitting of strings** between delimiter characters (as `strtok_r`, and with empty fields);
- the **points of Bézier curves**, by a de Casteljau scheme;
- **Knuth's lagged Fibonacci generator** of random fractions (TAOCP 3.6, his `rng-double.c`, which the plugin runs unchanged);
- **Vigna's SplitMix64**, a generator of 64-bit integers (his `splitmix64.c`, which the plugin runs unchanged too).

Versions 1.2, 1.3 and 1.4 add the primitives of overrides of Pharo's own methods, in the package `VM-Plugins-Primitives-Overrides` of the submodule: the printing of SmallIntegers ([Printing integers](#printing-integers)), the shortest printing of Floats ([Printing Floats](#printing-floats), with Ulf Adams's Ryu), the reading of decimal numbers ([Reading numbers](#reading-numbers), with Eisel and Lemire's method) and the blocks of SHA-256 ([SHA-256 blocks](#sha-256-blocks)). Each answers exactly what Pharo's code answers, or fails, and Pharo's code runs.

The first four come from the UtilsPlugin of the `pharo-10` branch (2023–2024), which is ported here with the same module, primitive names and argument orders. The port checks every argument and fixes the old bugs (see [Changes from pharo-10](#changes-from-pharo-10)). SplitMix64 is new in version 1.1 of the plugin, and follows the conventions of Knuth's generator.

The Smalltalk side is the package `VM-Plugins-Primitives` of [massimo-nocentini/vm-plugins-primitives.st](https://github.com/massimo-nocentini/vm-plugins-primitives.st), the submodule `plugins/UtilsPlugin/vm-plugins-primitives.st`. Each of its methods tries the plugin first. On a VM without it, or when a primitive fails, the method answers through a Smalltalk twin (`UtilsPluginSmalltalk`), which gives the same result bit for bit (NaN payloads aside), or signals the error. So the code runs on any VM, and the plugin only makes it faster.

## Files

| Path | What |
|---|---|
| `plugins/UtilsPlugin/src/common/UtilsPlugin.c` | the VM glue: the module functions and the 14 primitives |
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
- **WebAssembly VMs:** the plugin is built in, and adds 13,337 bytes to `pharo-web.wasm` (3,718 with `gzip -9`; measured with and without `FEATURE_PLUGIN_UTILS` in one build tree). Version 1.3 adds 32,876 bytes more (16,173 with `gzip -9`; the same build at 1.2 and 1.3): most of it the tables of Ryu (10.7 KB) and the powers of ten (15.6 KB). Version 1.4 adds 1,754 bytes (336 with `gzip -9`; builds of 8b3597aa1 at 1.3 and of it with 1.4).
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

## Primitive contract

Module `UtilsPlugin`, protocol 1 (`primitive_info`), version `UtilsPlugin 1.4`.

- **Version 1.1** adds the three primitives of SplitMix64 and changes none of the others. With a plugin of version 1.0 they fail, and `SplitMix64` answers through its Smalltalk twin.
- **Version 1.2** adds `primitive_printinteger` (see Printing integers) and changes none of the others. With an older plugin it fails, and the overrides that call it run Pharo's code.
- **Version 1.3** adds `primitive_printfloat` and `primitive_parsenumber` (see Printing Floats and Reading numbers) and changes none of the others. With an older plugin they fail, and the overrides that call them run Pharo's code.
- **Version 1.4** adds `primitive_sha256` (see SHA-256 blocks). With an older plugin it fails, and the overrides of SHA256 run Pharo's code. It also refuses a CompiledMethod where `primitive_strtok_r` and the Knuth generator take an object of bytes: the proxy's `isBytes` is true for a CompiledMethod, whose `firstIndexableField` is NULL, and 1.3 read (and, for a Knuth state, would write) from address 0, a crash natively and the bytes at address 0 in the WebAssembly VM. Nothing else of them changes.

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
- **Not run yet:** macOS, Windows and Linux arm64 build the plugin in CI. Their first CI run is the first test there, but the code is portable C99, with no assembly or OS call.
