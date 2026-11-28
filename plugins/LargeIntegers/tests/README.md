# LargeIntegers plugin tests

Tests and benchmark of the LargeIntegers plugin: the multiply, divide, Montgomery and gcd kernels
(`src/common/LargeIntegersKernels.c`), the glue that calls them
(`src/common/LargeIntegers.c`, from `smalltalksrc/VMMaker/LargeIntegersPlugin.class.st`),
and the crashes and undefined behaviour the rewrite removed.  The reference everywhere is
the plugin as it was before the kernels: every primitive must answer what it answered
(class, byte size, bytes, receiver identity, failure code), except where it used to crash
or read memory it did not own.

| entry point | needs | checks | time |
|---|---|---|---|
| `run-c-tests.sh [scale]` | a C compiler, python3 | kernels against frozen loops and oracles; the plugin through a mock VM | 30-80 s (scale 1), ~3 min (scale 10) |
| `run-image-tests.sh <vm-dir> <image> [reference-vm-dir]` | a built VM, a Pharo 12 image, python3 | repros, differential drivers, SUnit, in the real VM | ~10 s |
| `bench.sh <vm-dir> <image> [other-vm-dir]` | the same | ns per call, one or two VMs | 20-30 s per run and VM |

All three work from any directory, write nothing outside a temporary directory (except
`--record`, below) and use only sh, a C compiler (cc, clang or gcc) and the python3
standard library (run as `python3 -I`).  They exit 0 when every check passed.

## C tests: `run-c-tests.sh`

No VM, image or configured build: the plugin's C files are compiled with the repository's
VM headers, and `c/include/config.h` and `c/include/interp.h` stand in for the two headers
a build generates (type widths and byte order; the proxy version and primitive error codes
of the 64-bit Spur `interp.h`).

- **kernels** (`c/kernels_test.c`): `liDigitMultiply` and `liDigitDiv` digit for digit
  against frozen copies of the 32-bit loops the plugin ran before (kept in the test, so that
  the copies in `LargeIntegersKernels.c` cannot change both sides), and against a base-256
  schoolbook multiply and the reconstruction `a = q*b + r` with known `q` and `r`.
  Covered: the Moller-Granlund reciprocal (3M divisors and edges against the exact
  division), random small sizes, Karatsuba forced at thresholds 2..9 limbs, sizes around
  the production threshold with every partial-limb offset, squares, empty operands, product
  lengths n+m and n+m-1, result buffers full of garbage, sizes up to 10000 digits, a failing
  malloc (the 32-bit loop runs instead), adversarial digits (0, 1, FFFFFFFF, 80000000, ...),
  top dividend digits equal to the divisor's.  Squares, which take their own kernels, also
  against the base-256 multiply: one pointer passed twice (x * x) and a copy (equal digits
  at two places), every size around both squaring thresholds, one and two levels of
  Karatsuba squaring above them and the product's threshold, with every partial-limb
  offset; Karatsuba squaring forced at 2..9 limbs and squaring from 1..4 limbs, up to 200
  digits; top digit FFFFFFFF, 80000000 or 1, up to two zero digits above it
  (unnormalized); sizes up to 10000 digits; a failing malloc; operands equal but for one
  digit (a product, not a square); operands untouched.  Every random suite runs twice, with and
  without the dispatch to the 32-bit loops for the smallest operands.  Eight builds: the
  host's limbs (64-bit on x86_64 and aarch64), forced 32-bit limbs, and both with digits
  stored byte-swapped as on a big-endian host (`FAKE_BIGENDIAN`), under ASan+UBSan (when the
  compiler can, UBSan reports fatal); both limb sizes with `LI_STACK_LIMBS=1`, so that
  every scratch buffer is malloc'ed at the size the kernels compute and ASan checks that
  bound, under ASan+UBSan; both limb sizes again at -O2.
- **kernels, recursive division** (same program and builds): Burnikel & Ziegler's
  division against the frozen loop (quotient and the whole remainder buffer) and the
  reconstruction.  Divisors of `LI_BZ_LIMBS` - 1, `LI_BZ_LIMBS`, + 1, 2x - 1, 2x, 2x + 1,
  3x + 2 and 5x + 3 limbs, quotients of 1, 2, vn - 1, vn, vn + 1, 3vn + 5 and 10vn limbs,
  every partial-limb offset of both; short quotients of `LI_BZ_QUOTIENT_LIMBS` - 1, + 0,
  + 1 limbs, and divisors that many limbs longer than the quotient, over divisors of 2
  `LI_BZ_QUOTIENT_LIMBS` - 1 to 3 `LI_BZ_LIMBS` limbs; the recursion forced at thresholds
  2..9 limbs (short quotients from 1..6, Karatsuba sometimes at 2..6) on 40,000 small
  operands; operands up to 20,000 digits; dividends `q*v + r` built to make the estimates
  too large: divisors 80000000 over zeros or FFFFFFFF digits, all FFFFFFFF, ones in the
  low half; quotients of all-ones digits; `r = v - 1`, 0, `v - small`.  `liDivRemBZ` also
  called directly, on limbs, with the contract of Knuth's algorithm D (the dividend's top
  vn limbs below the divisor) rather than `liDigitDiv`'s (its top limb below the
  divisor's): 10,000 dividends whose top limbs equal the divisor's down to a lower limb,
  half of them a top block whose quotient reaches B^qb and is corrected, a path
  `liDigitDiv` never takes; against Knuth's algorithm D and `u = q v + r`, `r < v`.  A test
  hook (`LI_DIV_ADDBACK`) counts the add-backs of each correction loop: every loop must
  run, some twice, none three times (at scale 1 about 6,800 (64-bit limbs) and 6,100
  (32-bit limbs) add-backs at the production thresholds, 280,000 and 535,000 forced, and
  63,000 and 65,000 in the direct calls).  A failing malloc for the recursion's scratch
  alone (Knuth's algorithm D would fit on the stack): the 32-bit loop.  The scratch:
  `LI_STACK_LIMBS` limbs on the stack, one more malloc'ed, and a size larger than a
  `size_t` holds answered with no malloc (the 32-bit loop runs instead).
- **kernels, Montgomery** (same program and builds): `liDigitMontgomery` against a frozen
  copy of the plugin's Montgomery loop (`cDigitMontgomery:len:times:len:modulo:len:mInvModB:into:`,
  inlined in `primMontgomeryTimesModulo` before the kernel), both into zero digits, the
  operands untouched.  Every modulus of 1 to 300 digits through each path (the loop, CIOS,
  REDC of a product, REDC of a square); 40,000 random cases up to 300 digits, half of them
  with the thresholds forced down (CIOS from 1 digit, REDC from 1..9 limbs and for squares
  from 1..5, Karatsuba and Karatsuba squaring inside it from 2..6 limbs); sizes straddling
  each production threshold with every partial-limb offset; moduli all ones, 2^k - 1, with
  a top digit FFFFFFFF, 1 or 0 (unnormalized), 2^(32n - 32) + 1, adversarial digits;
  operands as long as the modulus and unreduced (all ones: T at or above 2^32n, the loop's
  `lastDigit`), shorter, empty, 1, and the modulus itself (T = m: the subtraction leaves
  0); x times itself through one pointer and through a copy; moduli of 513 to 5001
  digits; a failing malloc (the loop runs; small moduli stay on the stack); one operand
  of 1 or 2 digits, or of about half the modulus's limbs (where the product then REDC
  takes over from CIOS), as first or as second operand, around each production
  threshold.  And 10,000
  cases with a wrong inverse (random, one bit flipped, 0) or an even modulus, at the same
  thresholds, where the kernel must give the loop's own answer.  Mutations of the kernel
  that the suite was checked to catch: no odd-digit-count shift and a wrong (or no) Newton
  step for the 64-bit inverse (64-bit limbs), the comparison without the top limb (the
  loop's `lastDigit`) or strict, no carry propagation in REDC, the top limb of CIOS
  dropped, and a wrong inverse taken as right (64-bit limbs: with 32-bit limbs the
  kernels take the loop's steps digit for digit, carries included, and give its answer
  for any inverse).
- **kernels, gcd** (same program and builds): `liDigitGcd`, which `primDigitGcd` runs (a
  primitive the plugin before the kernels did not have), against Stein's binary algorithm
  over 32-bit words written in the test: 22,000 random pairs of up to 24 and 120 digits
  in the fill modes above, with zero digits on top (unnormalized), zeros, equal operands,
  one a multiple of the other, a common factor; both orders, results into garbage digits
  of the operands' length or a few more (zeros above the gcd, nothing written past them,
  the operands untouched).  An answer `LI_GCD_FIRST` or `LI_GCD_SECOND` (the gcd is that
  operand's magnitude) is resolved as the plugin resolves it, and must leave the result
  digits untouched and name the operand of the smaller magnitude (the second for equal
  ones, the nonzero one when the other is zero); a zero operand and equal operands must
  always come back so.  Fibonacci numbers of index 1 to 10,000 (20,000 at scale 2
  and more), whose quotients are all 1, the longest runs of Euclid's steps on the
  leading bits, against gcd(F(m), F(n)) = F(gcd(m, n)); shapes of 0 to 160 digits in
  each fill mode and with common powers of two; values next to 2^(32 k), k = 1..4, where
  the leading-bit steps end and machine words take over; a = q b + r with quotients of
  up to 40 digits (the division step).  20,000 random pairs with the run of steps ended
  early by tight cofactor bounds (1 to 2^32 - 1) and quotient limits (`LI_TUNABLE`), so
  that the matrix pass, the division step and their alternation meet every shape.
  Operands of 200 to 2000 digits with a known common factor: the answer divides both and
  is a multiple of that factor (the frozen division).  A failing malloc: -1 and nothing
  stored; equal operands and a zero one still answered (they need no scratch); an exact
  multiple, b (2^64 + 12345), whose first division needs scratch: -1 and nothing stored,
  then the operand once malloc works.  A first
  step that is a division (`liGcdFirstDivisions`, counted with `LI_TUNABLE`): 2000 pairs
  a = q b + r of 3 to 60 digits, half of them exact multiples, which must end at that
  division (`liGcdFirstExact`) and answer the operand, 3 b and b, whose quotient
  Knuth's test cannot take, and b B^k and b B^k + 12345 for the limb base B and k = 1
  to 3 (the shifted dividend's top limbs are those of b); Fibonacci neighbours, whose
  first step must not be a division.  Machine-word operands whose odd parts differ much
  in size (2^63 - 1, 2^64 - 1, 2^62 + 1, 3 2^61 and others with 2^k and 3 2^k, k = 0 to
  63): at most 10 binary steps of Stein's algorithm (`liGcd64Steps`), which took up to
  63 before its division.  `liGcdSmall` (two SmallIntegers' values) against Euclid's
  algorithm on their magnitudes: every pair of 21 edges (0, +-1, minVal, maxVal, 2^59,
  2^30 and their neighbours), and 100,000 pairs (times the scale) g x and g y with g of
  1 to 60 bits, both signs.  Division steps by
  Burnikel & Ziegler's division (`liGcdBZSteps`), as `liDigitDiv` takes it: four exact
  multiples and quotients with a remainder at the production thresholds, 2000 cases at
  forced thresholds (2 to 8 limbs), and a refused malloc of its scratch (algorithm D,
  the same answer).  Mutations of the kernel that the suite was checked to catch, with
  both limb sizes: the sign pattern of the cofactors taken from A instead of B, the second
  quotient of Knuth's test not compared (both make the kernel loop with 64-bit limbs:
  `LI_TIMEOUT` fails the run), the top limb of the shifted dividend dropped in the
  division step, the common power of two of the machine-word gcd dropped, the operands
  not ordered; and in the second round: no Burnikel & Ziegler in the division step, the
  wrong dividend length given to it, the zero top limb of the dividend dropped without
  the comparison, a remainder of one limb taken as zero, the remainder of the first
  division not shifted back, a shifted load reading the wrong limb, the first cofactors
  passed on changed, gcd(u, 1) = 1 taken for u < 3, and no first division (the counters
  fail); and in the third round: no division in the machine-word gcd (the step counter
  fails), no return after a zero remainder there (UBSan: ctz of 0), `LI_GCD_FIRST` for
  equal operands or `LI_GCD_SECOND` for a zero second one or for every exact multiple,
  the zero top limb dropped when the limb below equals the divisor's top limb (wrong
  answers), and, in the plugin, a negative or SmallInteger operand answered itself when
  the kernel names it (oracle.py); and in the fourth round, of the path of two
  SmallIntegers: the sign of a value not dropped (`testGcdSmall` and oracle.py, 1377
  mismatches), the gcd 2^60 of minVal taken as a SmallInteger (6), the value shifted by
  one tag bit with 64-bit oops (3677), the path taken when only one operand is a
  SmallInteger (2881).  Four changes give the same answers, and the suite passes them: SmallInteger maxVal as a gcd of two SmallIntegers left to the digits (`<` for `<=`), no
  cofactor bound (2^32 - 1 is never reached with 62-bit leading bits), 61 leading bits
  instead of 62 (Lehmer's algorithm is exact with any number), and no zero padding of the
  shorter operand before the matrix pass (its limbs above its length are already zero).
- **oracle**: the -O2 builds print 3000 products, 3000 squares (sizes around the squaring
  thresholds of both limb sizes, up to 2500 digits), 4000 quotients and remainders
  (1000 of them over the Burnikel & Ziegler threshold, a third adversarial) and 3000
  Montgomery products with the right inverse (moduli of 1 to 1000 digits around the
  thresholds of both limb sizes, half of them at forced thresholds) and 3000 gcds (0 to
  2500 digits, half of them with a common factor), which `c/oracle.py`
  checks with Python's integers: for Montgomery, T = (a b + U m) / 2^32n with
  U = -a b / m mod 2^32n, then T - m when T >= m, mod 2^32n.
- **calls** (`c/plugin_harness.c calls`): the plugin as a shared object, driven through a
  mock `struct VirtualMachine` with Spur-shaped objects (byte bodies malloc'ed apart at their
  rounded size, so ASan sees any access outside an object): 84,773 calls of every primitive
  over SmallIntegers, normalized, unnormalized and empty LargeIntegers of 1 to 2100 bytes
  (both sides of the plugin's 128-digit stack buffers and of Karatsuba) and wrong types:
  nil and a Float as receivers and pair arguments; nil, true, a ByteArray, a Float and
  LargeIntegers as shift counts and anyBit bounds; those and negative or 33-bit
  SmallIntegers as each of Montgomery's receiver and three arguments.  Then 320 multiplies
  of a receiver by itself, one object (x * x, as `squared` sends it; the pairs above
  multiply equal digits held in two objects): the pool, and LargeIntegers of 19 to 709
  bytes around the squaring thresholds, of 1500 to 40,000 bytes, with top digits
  FFFFFFFF, 80000000, 1, all ones.  Then 2016 Montgomery products with the right inverse,
  as modular exponentiation makes them, over moduli of 1 to 2000 digits (both sides of the
  128-digit stack buffer and of each threshold of the kernel; random, 2^k - 1, top digit
  FFFFFFFF or 0): operands as long as the modulus and shorter, a negative receiver, x
  times itself through one object (as `montgomeryRaisedTo:times:modulo:mInvModB:`
  squares) and times a copy, the modulus times x, x times 1, and the same with a wrong
  inverse.
  The answers must match `expected/mock-calls.sha256`, one SHA-256 per section and
  primitive (see `digest.py`), recorded from the plugin before the kernels (the
  same-object and the Montgomery sections, added last, later, from the same source: the
  digests above them did not change).
- **ub**: the shapes that made that plugin write past an object (left shift of an
  unnormalized receiver), read the word below two empty operands (subtract) and read slot 0
  of an empty operand (Montgomery): right answers, no ASan report.
- **oom**: every allocation of 36 calls fails in turn (72 injections, each in a forked
  child): PrimErrNoMemory, the stack untouched, no crash.  One of them a Montgomery
  product of 700 digits, whose kernel scratch is malloc'ed; seven of them gcds (a
  SmallInteger answer allocates nothing, nor does a gcd that is a LargePositiveInteger
  operand: that operand is the answer).
- **arity**: every primitive at every wrong argument count 0..4, the caller's frame filled
  with a word that is not an oop: PrimErrBadNumArgs, the stack untouched, that word never
  dereferenced (192 calls).
- **gcd** (`c/plugin_harness.c gcd`): `primDigitGcd` through the same mock VM, 15,704
  calls: every pair of the call set's pool, both orders, with LargeIntegers of 2^60 and
  2^61, SmallInteger minVal and maxVal held in (unnormalized) LargeIntegers, and a
  ByteArray; operands x g and y g of 1 to 2000 bytes each, of both signs; two
  SmallIntegers (the plugin's machine-word path, without calls of the VM): every pair of
  19 edges (0, +-1, minVal, maxVal, 2^59, 2^30 and their neighbours; minVal and 0 or
  minVal give the LargePositiveInteger 2^60) and 3000 pairs g x and g y, g of 1 to 60
  bits, cofactors of 1 to 20 bits, both signs; random
  operands of 4000 to 40,000 bytes, and a SmallInteger with them; g of 8 to 3000 bytes
  with q g (q of 1 to 6000 bytes, Burnikel & Ziegler's division for the long ones), 0,
  -g and a copy of g, both orders.  A line ends with `same rcv` or `same arg` when the
  answer is that very object, which oracle.py requires exactly when that operand is a
  LargePositiveInteger of the gcd's value and of the smaller magnitude (the argument for
  equal magnitudes, as Integer>>gcd: answers the argument's abs then: a new Integer for
  a negative argument); 319 lines carry it.  Each line gives the
  receiver, the argument and the answer in full, and `c/oracle.py` (kind P) checks it
  with Python's integers: the gcd of the magnitudes, a SmallInteger when it fits, else a
  LargePositiveInteger of its significant bytes; PrimErrBadArgument for an argument that
  is not an Integer and for a LargeInteger that is not normalized (a zero top byte, or a
  value that a SmallInteger holds), a failure for a receiver that is not an Integer.

`scale` (default 1, about 950,000 kernel cases per build) multiplies the random counts;
`run-c-tests.sh 10` runs about 9.3 million per build; the cases depend only on the scale,
not on the compiler.  `CC=gcc` or `CC=clang` picks the compiler; `--build DIR` keeps the
build and logs.  Each test program runs under `timeout` when there is one, for
`LI_TIMEOUT` seconds (300 x scale by default): a kernel that loops fails the run instead of
hanging it.

**The reference.**  The pre-kernel plugin is not kept in this directory.  Its answers are:
the digests of `calls` (and of the image drivers, below), the frozen loops, and the
expected outputs of the repros; the oracles do not depend on it.  To compare with it call by
call, give its source:

```
git show "$(git log -1 --format=%H --grep='sub-quadratic kernels' -- plugins/LargeIntegers)^:plugins/LargeIntegers/src/common/LargeIntegers.c" > /tmp/LargeIntegers-before.c
sh plugins/LargeIntegers/tests/run-c-tests.sh --reference-c /tmp/LargeIntegers-before.c
```

`calls` then also prints every call that differs, and `ub`, `oom` and `arity` run on the
reference, for information: it trips ASan on all three ub shapes, crashes on 26 of the oom
injections and fails all 180 arity calls of its primitives (it has no `primDigitGcd`).  `--record` (with `--reference-c`) rewrites
`expected/mock-calls.sha256` from the reference, for when the harness's call set changes.

## Image tests: `run-image-tests.sh`

```
sh plugins/LargeIntegers/tests/run-image-tests.sh build/build/vm path/to/Pharo12.0-SNAPSHOT-64bit-7d5f14cb47.image [reference-vm-dir]
```

`<vm-dir>` holds `pharo` (or `Pharo.app`) and its plugins; it is put in `LD_LIBRARY_PATH`,
since a build's `pharo` would otherwise find the libraries of its own build directory.
Each VM run works on a fresh copy of the image (with its `.changes`, and its `.sources`
linked) in a directory of its own, with a timeout (`LI_TIMEOUT`, 300 s; a run takes a few
seconds); a crash, a timeout
or an error exit fails the step.  The scripts are `st/lib.st` (one `Object>>li...` method per
primitive, whose only fallback answers the failure code, so image code never masks a
failure; a SmallInteger-only PRNG; operands built byte by byte) followed by a driver.

- **repros** (`st/repro.st`, one VM run each, compared with `expected/repros.txt`):
  `li01` the left shift of a 64,000,000-byte receiver holding 1 (a segmentation fault
  before); `li05` empty minus empty; `li06` Montgomery with an empty second operand made by
  the plugin (eight answers of stale eden bytes before, a failure now); `li07` eight
  primitives installed at the wrong arity (the caller's slots overwritten before); `arity`
  all 15 primitives x wrong counts 0..4 x two receivers, 3000 calls each from a method
  without temps (garbage, `#'bad argument'` or a segmentation fault before; now 120 of 120
  shapes answer `#'bad number of arguments'`).
- **diff** (`st/diff.st`): 86,417 calls, all pairs over 94 operands with add, sub, and, or,
  xor, compare, multiply and divide, shifts, anyBit, the normalizes, operands up to 8000
  digits, Montgomery, wrong types.  The 71 shapes the old plugin could not run safely run
  too, and must answer right (a shift equal to that of the normalized receiver, a
  Montgomery failure); with those lines put back as the old plugin's `SKIP-LI0x` lines, the
  output must match `expected/image-diff.sha256` (54 digests, per section and operation).
- **kernels** (`st/diff-kernels.st`): 6,297 multiplies and divisions over the kernel
  thresholds (Karatsuba at 192 bytes +-16, one-digit quotients, divisors around 24 digits,
  exact divisions, operands up to 40,000 bytes), then 1,596 Montgomery products over the
  thresholds of its kernel for both limb sizes (moduli of 5 to 300 digits, odd and even,
  random, all ones, top digit 1): unreduced all-ones operands (T at or above 2^32n), x * x
  through one object and through a copy, operands equal but for one digit (low, middle,
  top), m * x, x * 1, operands of 1 digit and of about half the modulus in either order,
  a wrong inverse, an even modulus, and squares whose REDC carries past its top limb;
  against `expected/image-kernels.sha256`.  The Montgomery section was added after the
  `done 6297 calls` line, whose digest, like every one above it, did not change; its
  digests were recorded, as the others, from the plugin before the kernels.
- **sunit** (`st/imagetests.st`): LargePositiveIntegerTest, LargeNegativeIntegerTest,
  IntegerTest, IntegerDigitLogicTest, SmallIntegerTest, NumberTest, FloatTest and
  FractionTest: no failure, no error.

With `[reference-vm-dir]`, diff and kernels also run on that VM (without the unsafe shapes)
and the two outputs must be identical line for line.  `--record` (needs the reference)
rewrites the two image digest files from the reference's output.  The digests were recorded
from a VM built before the kernels, and are identical for the current one; on that old VM
this script fails li01 (crash), li06, li07, arity and diff (wrong answers to the unsafe
Montgomery shapes), and passes li05, kernels and sunit.

## Benchmark: `bench.sh`

`st/bench.st`: ns per direct call of multiply and divide from 64 to 262,144 bits (n x n,
squares x * x and x times a copy of x, 2n / n, n / n, n x SmallInteger, n / SmallInteger,
unbalanced, short quotients over long divisors), the small operands where
the kernels pick the 32-bit loops or the limb code, a few other small calls, image
expressions, and Montgomery products (a * b and x * x, moduli of 128 to 65,536 bits) with
modular exponentiations.  With a second VM the runs alternate (`LI_BENCH_RUNS`, 3 by default) and the
table gives the medians and their ratio:

```
LI_BENCH_RUNS=5 sh plugins/LargeIntegers/tests/bench.sh old/build/vm image.image build/build/vm
```

Reference numbers (ns per call unless ms; Xeon Gold 6238R, clang 18 -O2, medians of 5
alternating runs; "before" is the plugin before the kernels):

| call, operand bits | before | after | after/before |
|---|---|---|---|
| mul 256x256 | 169 | 151 | 0.89 |
| mul 1024x1024 | 948 | 445 | 0.47 |
| mul 4096x4096 | 11,163 | 3,041 | 0.27 |
| mul 65536x65536 | 2,928,286 | 249,050 | 0.085 |
| mul 262144x262144 | 46.8 ms | 2.27 ms | 0.048 |
| div 128/64 | 373 | 236 | 0.63 |
| div 2048/1024 | 2,672 | 701 | 0.26 |
| div 131072/65536 | 6.41 ms | 1.11 ms | 0.17 |
| div 4096 / SmallInteger | 2,594 | 830 | 0.32 |
| SmallInteger x SmallInteger, // | 162 / 340 | 92 / 187 | 0.57 / 0.55 |
| image `(3 raisedTo: 100000) printString` | 38.6 ms | 10.3 ms | 0.27 |
| image `(3 raisedTo: 200000) squared` | 91.4 ms | 4.7 ms | 0.051 |
| image `(7 raisedTo: 300000) // (3 raisedTo: 200000)` | 434.6 ms | 50.6 ms | 0.12 |

Every other call on operands up to 128 bytes is 0.73-1.02 of before (add and sub gain
most, left shift and bit logic are at parity), except `normalize`, which allocates nothing
and pays the argument-count check: about +2.5 ns, +5%.  Above about 1 us, rows vary by 10%
or more on a busy host.

In C micro-benchmarks on this Xeon (Cascade Lake), code placement alone moves the time of
products, squares and divisions of operands below 32 digits by 10-25% either way between
two builds of the same code (the jump-conditional-code erratum): build both sides with
`-mbranches-within-32B-boundaries`, or compare in the image, before acting on such a
difference.

The recursive division (Burnikel & Ziegler, from 48 64-bit limbs) against the kernels
before it, same host and settings: div 32768/16384 bits 0.75, 65536/32768 0.61,
131072/65536 0.48 (1.02 ms to 0.49 ms), 524288/262144 0.28 (16.0 ms to 4.5 ms), image
`(7 raisedTo: 300000) // (3 raisedTo: 200000)` 0.39 (47.9 ms to 18.8 ms); the rows below
3072 bits run the same code as before.

The squaring kernels, against the same plugin without them (medians of 3 alternating runs,
same host; every other row within noise):

| call, operand bits | without | with | ratio |
|---|---|---|---|
| sqr 1024 (x * x / x * copy of x) | 434 / 426 | 365 / 366 | 0.84 / 0.86 |
| sqr 2048 | 1,015 / 1,141 | 786 / 802 | 0.77 / 0.70 |
| sqr 4096 | 3,408 / 3,389 | 1,998 / 2,220 | 0.59 / 0.66 |
| sqr 65536 | 254,553 / 256,656 | 175,923 / 174,797 | 0.69 / 0.68 |
| sqr 262144 | 2.31 ms / 2.32 ms | 1.59 ms / 1.59 ms | 0.69 / 0.69 |
| image `(3 raisedTo: 200000) squared` | 4.84 ms | 3.38 ms | 0.70 |
| image 10 squarings of 3^200000 | 34.1 ms | 23.1 ms | 0.68 |

The Montgomery kernel, against the plugin before it (built from the commit before, the rest
of the VM the same; medians of 5 alternating runs, same host).  The other 201 rows run the
same code on both sides: their ratios scatter from 0.74 to 1.19 with code placement and
host noise (see above), geometric mean 0.99.

| call, modulus bits | before (a * b / x * x) | after | ratio |
|---|---|---|---|
| mont 128 (4 digits: the 32-bit loop on both sides) | 146 / 145 | 148 / 144 | 1.01 / 1.00 |
| mont 256 | 213 / 209 | 177 / 173 | 0.83 / 0.83 |
| mont 512 | 477 / 467 | 265 / 278 | 0.55 / 0.60 |
| mont 1024 | 1,648 / 1,668 | 572 / 522 | 0.35 / 0.31 |
| mont 2048 | 5,478 / 5,490 | 1,796 / 1,510 | 0.33 / 0.27 |
| mont 4096 | 22,567 / 22,795 | 6,160 / 5,302 | 0.27 / 0.23 |
| mont 8192 | 86,878 / 87,030 | 21,846 / 18,972 | 0.25 / 0.22 |
| mont 16384 | 343,790 / 342,361 | 77,893 / 69,487 | 0.23 / 0.20 |
| mont 65536 | 5.43 ms / 5.46 ms | 1.05 ms / 0.98 ms | 0.19 / 0.18 |
| image `base raisedTo: e modulo: m`, 1024 bits (RSA-like: base, e and odd m random) | 2.14 ms | 0.72 ms | 0.34 |
| image `base raisedTo: e modulo: m`, 2048 bits | 13.1 ms | 3.81 ms | 0.29 |
| image `base raisedTo: e modulo: m`, 4096 bits | 106.7 ms | 26.0 ms | 0.24 |
| image `(3 raisedTo: 5000) raisedTo: (7 raisedTo: 600) modulo: (2 raisedTo: 4253) - 1` | 47.6 ms | 11.6 ms | 0.24 |

The 128-bit row runs the same 32-bit loop as before, now one call away (see the C
micro-benchmark below for the small moduli).

## Kernel thresholds

Measured on the same host with `LI_TUNABLE` builds (32-bit limbs with `-DLI_LIMB_BITS=32` on
x86_64, not on a 32-bit host):

| knob | 64-bit limbs | 32-bit limbs | measurement |
|---|---|---|---|
| `LI_KARATSUBA_LIMBS` (shorter operand) | 24 (48 digits, 1536 bits) | 32 | 16..32 within 2%; Karatsuba/schoolbook 0.93 at 24 limbs, 0.78 at 64, 0.36 at 512 |
| `LI_MUL_LOOP_DIGIT_PRODUCT` (the 32-bit loop when digits x digits <= it, short operand >= 3 digits) | 25 | (below Karatsuba) | 5x5 digits: loop 24.3 ns, limbs 27.6; 5x6: 31.8, 28.3 |
| `LI_DIV_LOOP_QUOTIENT_DIGITS` (the 32-bit loop for quotients up to it, divisor < 24 digits) | 1 | 2 | 1, 2 and 3 equal within noise in the image |
| `LI_SQR_BASECASE_LIMBS` (squares of at least this many limbs take the squaring kernels) | 3 | 11 | 64-bit: below 3 limbs the one-limb stream and the 32-bit loop run first; 6 digits: square 26.2 ns, product 32.6. 32-bit, from the wasm build (emcc -m64 -sMEMORY64=2 -O2, node 25), square/loop for one pointer and a copy: 8 digits 1.03 / 1.13, 10 1.01 / 1.04-1.08, 11 0.89-0.91 / 0.97, 12 0.90 / 0.97, 14 0.83 / 0.88, 16 0.85 (copy); on x86_64 with 32-bit limbs the square wins from 8 (0.95) |
| `LI_SQR_KARATSUBA_LIMBS` | 44 (88 digits) | 48 | schoolbook squaring is 0.52-0.55 of schoolbook multiplication from 20 limbs on (64-bit limbs; 0.61-0.75 from 12 with 32-bit limbs); one level of Karatsuba squaring over it: 1.01 at 38 limbs, 0.98 at 42, 0.97 at 47, 0.89 at 59 (64-bit); 1.02 at 42, 0.98 at 53 (32-bit); thresholds 36..48 within 2% (64-bit), 44..52 within 1% (32-bit) |
| `LI_BZ_LIMBS` (Burnikel & Ziegler when divisor and quotient both have this many limbs; its recursion's base) | 48 (96 digits, 3072 bits) | 32 | below: 64-bit limbs 1.01-1.02 of Knuth D at 32..44 limbs with thresholds 24..40; 32-bit limbs 1.03-1.10 at 16..24 limbs with 16..24; at it: 0.95 and 0.92-0.98 |
| `LI_BZ_QUOTIENT_LIMBS` (with a divisor of `LI_BZ_LIMBS` limbs, Burnikel & Ziegler for a shorter quotient of at least this many limbs, the divisor at least this many longer) | 24 | 12 | see below |
| `LI_MONT_LOOP_DIGITS` (Montgomery: the 32-bit loop for moduli of fewer digits, CIOS from there) | 6 | 12 | 64-bit: CIOS / loop 1.25-1.29 at 4 digits; at 5, 0.92-0.98 with clang but 1.11-1.13 with gcc 13, and 1.06-1.16 (gcc 1.18-1.28) with an operand of 1 digit or of half the modulus; 0.75-0.79 at 6 (gcc 0.85-0.86; 0.92 and 1.01 with a 1-digit operand), 0.52-0.55 at 8. 32-bit, from the wasm build: 1.04 at 12 digits, 0.97 at 14, 0.95 at 16 (on x86_64 with 32-bit limbs already 0.99 at 7, 0.95 at 8); 12 so that squares take REDC from there (below) |
| `LI_MONT_SQR_LIMBS` (Montgomery of x * x, the same digits, or of a product by an operand of at most half the modulus's limbs, rounded up: the square or the product, then REDC, from this many limbs) | 10 | 12 | 64-bit: square and REDC / CIOS 1.11-1.19 at 3 limbs, 1.00 at 8, 0.98-0.99 at 9, 0.92-1.02 at 10, 0.92 at 11, 0.89-0.93 at 12, 0.82-0.83 at 32, 0.60-0.61 at 1024. Wasm: 0.93 at 12 limbs, 0.88 at 16, 0.80 at 32, 0.57 at 1024. A 1-digit operand, product and REDC / CIOS: 64-bit 1.04-1.07 at 3-4 limbs, 0.97-1.04 at 4-6, 0.84-0.90 at 6-8, 0.78 at 17, 0.70 at 32; 32-bit (x86_64) 0.79 at 12, 0.74 at 33-64.  An operand of half the modulus, rounded up: 64-bit 0.96-1.02 at 6-7 limbs, 0.96 at 8, 0.92 at 10, 0.88 at 12; wasm 0.98 at 12 limbs, 0.94 at 13, 0.91 at 21, 0.87 at 33.  Of two thirds or three quarters: 0.95-1.05 either way, so CIOS keeps them |
| `LI_MONT_MUL_LIMBS` (Montgomery of a * b: the product, then REDC, from this many limbs) | 36 | 72 | 64-bit: product and REDC / CIOS 1.03-1.08 at 12..28 limbs, 1.01-1.02 at 32-34, 0.94-0.95 at 36, 0.92-0.94 at 38..46, 0.97-0.99 at 48-50 (Karatsuba splitting at its own threshold), 0.89-0.94 at 52..64, 0.70 at 512. Wasm: 0.99-1.00 at 56..64 limbs, 0.96 at 72, 0.93 at 88, 0.88 at 128 (x86_64 with 32-bit limbs: 1.00 at 68, 0.98 at 72, 0.95 at 76) |

The squaring thresholds come from a C micro-benchmark over `liDigitMultiply` (best of 7
runs of 10 ms per size, one pinned core, clang 18 -O2), squares against products of two
different operands of the same length, 1 to 2000 limbs in steps of 15%: the square is never
slower (1.02 at most, at the sizes where both run the same code, noise) and takes, of the
product's time:

| limbs | 3 | 8 | 16 | 25 | 44 | 101 | 308 | 1084 | 2000 |
|---|---|---|---|---|---|---|---|---|---|
| 64-bit limbs | 0.80 | 0.78 | 0.64 | 0.61 | 0.63 | 0.69 | 0.67 | 0.69 | 0.68 |
| 32-bit limbs | 1.00 | 0.96 | 0.84 | 0.79 | 0.61 | 0.61 | 0.66 | 0.67 | 0.66 |

(The 32-bit row is from x86_64 with the squaring kernels from 8 limbs; they now start at
11, the wasm build's threshold, and squares of 8 to 10 limbs run the 32-bit loop.)  In the
wasm build, products of 1 to 4 digits, which never reach the squaring code, take 1 to 2 ns
more than before the squaring kernels (5-10%; 0.98-1.00 between two builds of the same
code): the 32-bit loop is the same, inlined into a larger function.

Equal digits in two places cost a memcmp more (0.62 to 0.89 of the product with 64-bit
limbs); operands of the same length that differ only in their top digit, the worst case of
that comparison, 1 to 4 ns more than before.  Measured with
`-mbranches-within-32B-boundaries` on both sides: without it, the alignment of the
unchanged 32-bit loop moved the time of products of 4 to 24 digits by up to 25% either
way between two builds of the same code (the Xeon's jump-alignment erratum).

The recursive division against Knuth's algorithm D (`liBZLimbs` set past every size), ns
per `liDigitDiv` of a random 2n-limb dividend by an n-limb divisor, or 10n by n; a C
program that includes `LargeIntegersKernels.c` with `LI_TUNABLE`, best of 4 runs pinned
to one core, clang 18 -O2 (gcc 13 -O2 for the last column):

| n limbs | 64-bit 2n/n: Knuth D | BZ/Knuth D | 10n/n | 32-bit 2n/n | 10n/n | 64-bit 2n/n, gcc |
|---|---|---|---|---|---|---|
| 48 | 3,176 | 0.95 | 0.95 | 0.88 | 0.88 | 0.80 |
| 64 | 5,359 | 0.92 | 0.94 | 0.78 | 0.81 | 0.78 |
| 128 | 20,656 | 0.77 | 0.77 | 0.68 | 0.69 | 0.61 |
| 256 | 76,724 | 0.65 | 0.66 | 0.57 | 0.57 | 0.47 |
| 1024 | 1,160,104 | 0.42 | 0.42 | 0.36 | 0.36 | 0.28 |
| 4096 | 18,337,563 | 0.25 | 0.25 | 0.21 | 0.21 | 0.16 |
| 10000 | 109,149,964 | 0.18 | | 0.15 | | 0.11 |

Quotients of 48..65 limbs (64-bit) by divisors of 48..2048 limbs: 0.67-0.98; of 101 or 201
limbs: 0.46-0.99; with 32-bit limbs, quotients of 32..201 limbs: 0.39-0.94.  No shape
measured slower than Knuth D at or above the thresholds.

A quotient shorter than `LI_BZ_LIMBS` is one top block: Knuth D on the top of the divisor,
then the product of the quotient with the rest.  Measured against Knuth D alone with
production builds (constant thresholds) in one program, best of 7 alternating runs pinned
to one core: on x86_64 with clang 18 -O2 and `-mbranches-within-32B-boundaries`, in wasm
with emcc -m64 -sMEMORY64=2 -O2 under node 25; quotient / divisor limbs:

| limbs | 64-bit | | 32-bit (x86_64) | | 32-bit (wasm) |
|---|---|---|---|---|---|
| 24 / 48, 64 | 0.97, 1.01 | 12 / 32, 48 | 0.85, 0.82 | 12 / 32, 48 | 0.95, 0.90 |
| 24 / 96, 256, 1000 | 0.90, 0.89, 0.89 | 12 / 96, 1000 | 0.74, 0.73 | 12 / 96, 1000 | 0.81, 0.74 |
| 28 / 56, 96, 1000 | 0.95, 0.88, 0.84 | 24 / 48, 64 | 0.85, 0.82 | 24 / 48, 64 | 0.92, 0.88 |
| 32 / 64, 96, 1000 | 0.93, 0.87, 0.84 | 24 / 200, 1000 | 0.75, 0.78 | 24 / 200, 1000 | 0.74, 0.73 |
| 40 / 80, 512, 1000 | 0.86, 0.80, 0.78 | 32 / 64, 1000 | 0.80, 0.66 | 30 / 60 | 0.96 |

Lower thresholds: with 64-bit limbs, quotients of 16..20 limbs are 0.91-1.16 (the product
with the rest is schoolbook below `LI_KARATSUBA_LIMBS`); with 32-bit limbs, quotients of
8 limbs gain from 40-limb divisors on (0.96 wasm, 0.88 x86_64), but are 0.995 at 8 / 32
and 1.015 at 24 / 32 on wasm.  Without the condition on the divisor's length: 1.03 at
30 / 48, 1.04 at 40 / 48, 1.00 at 36 / 56 and 40 / 64 (64-bit), 1.02 at 28 / 32 (32-bit,
x86_64).  In the image (`bench.sh`, medians of 5 alternating runs, against the plugin
before Burnikel & Ziegler, whose calls also allocate and shift): div 7680/6144 bits (24 /
96 limbs) 0.99, 18432/16384 (32 / 256) 0.96, 67072/65536 (24 / 1024) 0.95, 68096/65536
(40 / 1024) 0.85.

The Montgomery thresholds come from a C micro-benchmark over `liDigitMontgomery` (best of 7
runs of 10 ms per size, one pinned core, clang 18 -O2 with `-mbranches-within-32B-boundaries`;
the 32-bit limbs from the wasm build, emcc -m64 -sMEMORY64=2 -O2 under node 25), each path
forced in turn on a modulus with its top bit set and operands as long as it.  The kernel at
the production thresholds, as a fraction of the time of the loop it replaces, as it was in
the plugin before the kernel (`primMontgomeryTimesModulo` of the commit before, cut out as
a function; the wasm rows under node --no-liftoff, after a warm-up):

| digits | 1 | 2..4 | 5 | 8 | 16 | 32 | 64 | 128 | 512 | 2048 |
|---|---|---|---|---|---|---|---|---|---|---|
| 64-bit limbs, a * b | 0.96 | 0.99-1.01 | 0.98 | 0.54 | 0.37 | 0.32 | 0.31 | 0.28 | 0.23 | 0.17 |
| 64-bit limbs, x * x | 0.96 | 0.99-1.00 | 0.99 | 0.53 | 0.37 | 0.28 | 0.26 | 0.24 | 0.20 | 0.17 |
| 64-bit limbs, 1 digit * b | 0.96 | 0.99 | 1.00 | 0.69 | 0.50 | 0.30 | 0.26 | 0.26 | 0.24 | 0.19 |
| 64-bit limbs, a * 1 | 0.95 | 0.98-0.99 | 0.98 | 0.67 | 0.45 | 0.30 | 0.26 | 0.26 | 0.24 | 0.20 |
| 64-bit limbs, half the digits * b | 0.95 | 0.98-0.99 | 0.99 | 0.63 | 0.41 | 0.32 | 0.30 | 0.29 | 0.25 | 0.19 |
| 32-bit limbs (wasm), a * b | 1.07 | 0.99-1.03 | 0.99 | 1.00 | 0.96 | 0.91 | 0.90 | 0.80 | 0.58 | 0.43 |
| 32-bit limbs (wasm), x * x | 1.07-1.19 | 0.99-1.03 | 1.01 | 1.01 | 0.85 | 0.73 | 0.72 | 0.65 | 0.54 | 0.42 |
| 32-bit limbs (wasm), 1 digit * b | 1.05 | 0.99-1.00 | 1.00 | 0.99 | 0.76 | 0.65 | 0.62 | 0.62 | 0.60 | 0.50 |
| 32-bit limbs (wasm), a * 1 | 1.06 | 1.03-1.06 | 1.04 | 1.02 | 0.74 | 0.65 | 0.62 | 0.62 | 0.60 | 0.51 |
| 32-bit limbs (wasm), half the digits * b | 1.08 | 0.99-1.00 | 1.00 | 0.99 | 0.94 | 0.81 | 0.84 | 0.79 | 0.63 | 0.48 |

Below `LI_MONT_LOOP_DIGITS` both sides run the same loop: `liDigitMontgomery` runs it
itself (its one call is inlined there; the limb code, with its scratch on the stack, is a
function apart), so the kernel costs one call more than the loop inlined in the
primitive, about 0.5 ns, +5% at 1 digit in wasm (13 ns); in a wasm32 build (4-byte
pointers) 1.01-1.05 from 1 to 8 digits.  In the image (medians of 21 paired, alternating
runs pinned to one core, against the plugin before the kernel; a second copy of that
plugin measured 0.995-1.005): direct calls with a SmallInteger or a 64-bit modulus 1.02,
128-bit 1.01, a wrong inverse 1.01, 192-bit (6 digits, CIOS) 0.97; modular
exponentiation with a SmallInteger modulus 1.02, with 64 and 128-bit moduli 1.00.  With
the loop called from a function that also held the limb code's scratch frame, the
direct calls measured 1.03-1.06.  A shorter operand
is scanned second: CIOS goes over the longer one, and the product then REDC takes over
from `LI_MONT_SQR_LIMBS` limbs when the shorter one has at most half the limbs.

With 32-bit limbs CIOS is the loop's own algorithm over limbs in scratch memory; the gain
is in the squares and in Karatsuba above.  REDC takes two rows per pass over the modulus:
at 1024 limbs, 0.65 of CIOS (product and REDC) where one row per pass took 0.76.  CIOS
with two limbs of the first operand per pass (four products) measured no faster (1.00) and
was not kept.  With gcc 13 -O2 the CIOS loop is slower than clang's (0.47 of the 32-bit loop
at 32 digits, against 0.33), and product and REDC overtake it from about 8 limbs; the
thresholds are clang's, the compiler of these builds.

## Not covered

A run on a 32-bit host, a big-endian host (only the emulated digit order), aarch64,
Windows, macOS or wasm: the C tests assume a 64-bit host, and the image tests and the
benchmark were run on x86_64 Linux only (the thresholds of 32-bit limbs come from C
micro-benchmarks built for wasm, not from the plugin in the wasm VM).  A real out-of-memory
in the image, or a real malloc failure in the kernels (only injected ones).  The Smalltalk
simulation of the plugin.  The thresholds of a plugin built with gcc.
