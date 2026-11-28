/* LargeIntegersKernels.h: the multiply, divide, Montgomery and gcd kernels of the
 * LargeIntegers plugin.
 *
 * Hand-written C (src/common/LargeIntegersKernels.c) called by LargeIntegers.c, which is
 * generated from LargeIntegersPlugin.class.st by Slang and then adapted by hand (see the
 * header of LargeIntegers.c).  They work on the plugin's 32-bit digits: little-endian
 * digits of a LargeInteger's bytes, each one stored through SQ_SWAP_4_BYTES_IF_BIGENDIAN.
 * Include after the VM headers that define sqInt.
 */
#ifndef LARGE_INTEGERS_KERNELS_H
#define LARGE_INTEGERS_KERNELS_H

/* Slang spells a send of liDigitMultiply:len:with:len:into:len:,
   liDigitDiv:len:rem:len:quo:len:, liDigitMontgomery:len:times:len:modulo:len:mInvModB:into:,
   liDigitGcd:len:with:len:into:len: and liGcdSmall:with:
   (LargeIntegersPlugin) as these function names. */
#define liDigitMultiplylenwithlenintolen liDigitMultiply
#define liDigitDivlenremlenquolen liDigitDiv
#define liDigitMontgomerylentimeslenmodulolenmInvModBinto liDigitMontgomery
#define liDigitGcdlenwithlenintolen liDigitGcd
#define liGcdSmallwith liGcdSmall

/* Not exported from the plugin library, where the VM would find them as primitives. */
#if defined(__GNUC__) && !defined(_WIN32)
# define LI_KERNEL __attribute__((visibility("hidden")))
#else
# define LI_KERNEL
#endif

/* Store into the resLen digits at pWordRes the low resLen digits of the product of the
   shortLen digits at pWordShort and the longLen digits at pWordLong.  Every result digit
   is written, whatever it held before.  The operands may be the same digits; the result
   must not overlap them.  This is what cDigitMultiply:len:with:len:into:len: computes
   into digits that start out all zero.  Never fails: when scratch memory cannot be
   allocated, the 32-bit schoolbook loop runs instead. */
LI_KERNEL void liDigitMultiply(unsigned int *pWordShort, sqInt shortLen, unsigned int *pWordLong, sqInt longLen,
				unsigned int *pWordRes, sqInt resLen);

/* Knuth's algorithm D, as cDigitDiv:len:rem:len:quo:len: runs it.  pDiv holds divLen
   digits: the divisor shifted left until the top bit of its digit divLen - 2 is set, and
   a zero digit divLen - 1.  pRem holds the remLen digits of the dividend shifted left by
   the same count.  Stores the quoLen = remLen - divLen + 1 digits of the quotient at
   pQuo, and leaves the shifted remainder in the low divLen - 1 digits of pRem, with
   zeros above.  Never fails: other operand shapes, and a failed scratch allocation, run
   the 32-bit loop of cDigitDiv:len:rem:len:quo:len: instead. */
LI_KERNEL void liDigitDiv(unsigned int *pDiv, sqInt divLen, unsigned int *pRem, sqInt remLen,
				unsigned int *pQuo, sqInt quoLen);

/* Montgomery's multiplication, as cDigitMontgomery:len:times:len:modulo:len:mInvModB:into:
   computes it.  a and b are the firstLen and secondLen digits at pFirst and pSecond, m
   the n = thirdLen digits at pThird; firstLen, secondLen <= n, and secondLen > 0 when
   firstLen > 0.  a and b need not be below m, and may be the same digits.  pRes holds n
   digits, all zero on entry (the loop adds into them).  Each of n steps adds u m to the
   sum, u = (its low digit) * mInv mod 2^32, and drops that low digit.  When
   mInv m = -1 mod 2^32 the digit dropped is zero, and the sum is T = (a b + U m) / 2^(32 n)
   for the one U < 2^(32 n) that makes a b + U m a multiple of 2^(32 n): the kernel
   computes it over limbs, and stores at pRes the n low digits of T - m when T >= m, else
   of T.  Otherwise (m even, or a wrong mInv) the digits dropped are not zero and the
   answer depends on the steps: the 32-bit loop of the plugin runs, as it does on other
   shapes and when scratch memory cannot be allocated.  Never fails. */
LI_KERNEL void liDigitMontgomery(unsigned int *pFirst, sqInt firstLen, unsigned int *pSecond, sqInt secondLen,
				unsigned int *pThird, sqInt thirdLen, unsigned int mInv, unsigned int *pRes);

/* Store at pRes the resLen low digits of the greatest common divisor of the firstLen
   digits at pFirst and the secondLen digits at pSecond (magnitudes; zero digits on top
   are allowed), zeros above it, and answer its significant digit count: at most the
   significant digit count of the smaller nonzero operand, and so at most resLen when
   resLen is at least that count.  pRes overlaps neither operand.  Lehmer's algorithm
   over limbs, as Integer>>gcd: runs it on LargeIntegers.
   Or, storing nothing, answer LI_GCD_FIRST or LI_GCD_SECOND when the gcd is the
   magnitude of that operand and the kernel knows it without computing it: the second
   for equal magnitudes and when both are zero, the nonzero one when the other is zero,
   the smaller one when it divides the larger at the first step (a division, from the
   digits).  Other gcds equal to an operand come as digits.  Answers -1, storing nothing,
   when scratch memory cannot be allocated: never for zero or equal operands, which need
   none, but possibly for an exact first division, whose scratch holds the shifted
   operands above LI_STACK_LIMBS limbs. */
#define LI_GCD_FIRST (-2)
#define LI_GCD_SECOND (-3)
LI_KERNEL sqInt liDigitGcd(unsigned int *pFirst, sqInt firstLen, unsigned int *pSecond, sqInt secondLen,
				unsigned int *pRes, sqInt resLen);

/* SmallIntegers of Spur, tested and converted without calls of the VM (an external plugin
   reaches isIntegerObject(), integerValueOf() and integerObjectOf() through function
   pointers): the tag bit 1, and the value above 3 tag bits with 64-bit oops, 1 with 32-bit
   ones.  liSmallOop() takes a value from SmallInteger minVal to maxVal.  Slang spells
   liIsSmall:, liSmallValue:, liSmallOop: and liSmallMax (LargeIntegersPlugin) so. */
#define liIsSmall(oop) ((oop) & 1)
#define liSmallValue(oop) ((sqInt) (oop) >> (BytesPerOop == 8 ? 3 : 1))
#define liSmallOop(value) ((sqInt) (((usqInt) (value) << (BytesPerOop == 8 ? 3 : 1)) | 1))
#define liSmallMax() (BytesPerOop == 8 ? (sqInt) 0x0FFFFFFFFFFFFFFFLL : (sqInt) 0x3FFFFFFF)

/* The greatest common divisor of the magnitudes of a and b, the values of two
   SmallIntegers: 0 when both are zero.  Machine words only (Stein's binary algorithm, as
   liDigitGcd ends), no digits and no scratch: for primDigitGcd of two SmallIntegers.
   Never fails.  The gcd is a SmallInteger's value except for SmallInteger minVal and 0
   or minVal, whose gcd is its magnitude. */
LI_KERNEL unsigned long long liGcdSmall(sqInt a, sqInt b);

#endif /* LARGE_INTEGERS_KERNELS_H */
