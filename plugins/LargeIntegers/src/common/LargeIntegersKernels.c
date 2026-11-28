/* LargeIntegersKernels.c: the multiply, divide, Montgomery and gcd kernels of the
 * LargeIntegers plugin.
 *
 * LargeIntegers.c (generated from LargeIntegersPlugin.class.st by Slang, then adapted by
 * hand: see its header) calls liDigitMultiply(), liDigitDiv() and liDigitMontgomery()
 * where the plugin used to run its loops over 32-bit digits, and liDigitGcd() for
 * primDigitGcd; see LargeIntegersKernels.h for what each one computes.  The answers are digit for digit those of the loops:
 * quotient and remainder digits are unique, and so are the low resLen digits of a
 * product and, when mInv is the inverse the image computes, a Montgomery product.
 *
 * Where the C compiler has 128-bit arithmetic on a 64-bit host, the kernels compute over
 * 64-bit limbs (two digits each), else over 32-bit limbs (one digit each):
 * - multiplication: schoolbook, and Karatsuba once the shorter operand has
 *   LI_KARATSUBA_LIMBS limbs (an unbalanced product is cut into pieces of the shorter
 *   operand's length); a short operand of one 64-bit limb streams over the digits;
 * - squaring, when both operands are the same digits (one pointer, as for x * x, or
 *   equal contents) of at least LI_SQR_BASECASE_LIMBS limbs: schoolbook squaring, each
 *   cross product once, and Karatsuba squaring (three half-size squares) from
 *   LI_SQR_KARATSUBA_LIMBS limbs on; 0.6 to 0.9 of the time of the product;
 * - division: Knuth's algorithm D, each quotient limb estimated with the Moller-Granlund
 *   2-by-1 division by a precomputed reciprocal of the top divisor limb, then corrected
 *   with the next divisor limb as Knuth does; a single-limb divisor takes a plain loop.
 *   Once the divisor and the quotient both have LI_BZ_LIMBS limbs, Burnikel & Ziegler's
 *   recursive division in GMP's divide-and-conquer shape (mpn_dcpi1_div_qr): the quotient
 *   in blocks of the divisor's length, top block first, each block's halves estimated
 *   from the top half of the divisor (recursively, down to algorithm D) and corrected
 *   with the product of the rest (Karatsuba) and at most two add-backs.  A quotient of
 *   LI_BZ_QUOTIENT_LIMBS limbs or more over a divisor at least that much longer is one
 *   such block: algorithm D on the top of the divisor, then the product of the rest;
 * - Montgomery multiplication, when mInv m = -1 mod 2^32: CIOS (the product and the
 *   reduction interleaved, limb by limb, over the longer operand) from
 *   LI_MONT_LOOP_DIGITS digits on, with mInv lifted to -1/m mod 2^64 by a Newton step;
 *   from LI_MONT_MUL_LIMBS limbs on the full product (Karatsuba), or from
 *   LI_MONT_SQR_LIMBS limbs the square (the squaring kernels) of the same digits or the
 *   product by an operand of at most half the modulus's limbs, then Montgomery's REDC,
 *   two rows per pass.  An odd digit count, with 64-bit limbs, takes the first operand
 *   one digit higher.
 * - greatest common divisor: Lehmer's algorithm (Knuth's Algorithm L, as Integer>>gcd:
 *   runs it in the image) over limbs: Euclid's steps on the 62 leading bits, then one pass
 *   of the cofactor matrix over the limbs, or a division step for a large quotient (by
 *   Burnikel & Ziegler's division where a division would take it); Stein's binary
 *   algorithm once both fit 64 bits, after a division when their sizes differ much.  Equal
 *   operands and a zero one need no scratch and no copy: the kernel answers which
 *   operand the gcd is (LI_GCD_FIRST, LI_GCD_SECOND); a first step that is a division (a
 *   multiple, a large quotient) reads the operands from their digits, and a multiple ends
 *   there, answering the smaller operand so.  Two SmallIntegers take Stein's steps on
 *   their values at once (liGcdSmall), with no digits.
 * The operands are copied into limbs in scratch memory (on the stack up to
 * LI_STACK_LIMBS limbs, else malloc'ed) and the results copied back as digits, so a
 * kernel reads and writes exactly the digits it is given.
 * The original 32-bit loops (liDigitMultiply32, liDigitDiv32, liDigitMontgomery32) still
 * run in place where they are faster, for the smallest operands
 * (LI_MUL_LOOP_DIGIT_PRODUCT, LI_DIV_LOOP_QUOTIENT_DIGITS, LI_MONT_LOOP_DIGITS), and when
 * the malloc fails: no new failure.  The Montgomery loop also runs when mInv is not
 * -1/m mod 2^32 (m even, or a wrong mInv), where its answer depends on its steps.
 *
 * Compile-time knobs, for tests and tuning: LI_LIMB_BITS (64 or 32), the thresholds
 * above, LI_STACK_LIMBS, LI_MALLOC/LI_FREE (the kernels never ask for more than a size_t
 * holds: the 32-bit loop runs instead), LI_TUNABLE (makes the thresholds variables),
 * LI_DIV_ADDBACK (counts the add-backs of the recursive division), LI_GCD_COFACTOR_MAX,
 * LI_GCD_SMALL_QUOTIENT and LI_GCD64_DIVIDE_BITS (see the gcd).
 */

#include "config.h"
#include <stdlib.h>
#include <string.h>

#include "sqConfig.h"
#include "memoryAccess.h"	/* sqInt, SQ_SWAP_4_BYTES_IF_BIGENDIAN */
#include "sqPlatformSpecific.h"	/* after sqInt: the macOS one uses it, includes nothing for it */

#include "LargeIntegersKernels.h"

#if !defined(LI_LIMB_BITS)
# if defined(__SIZEOF_INT128__) && !defined(__wasm__) && (defined(__x86_64__) || defined(__aarch64__))
#  define LI_LIMB_BITS 64
# else
#  define LI_LIMB_BITS 32
# endif
#endif

#if LI_LIMB_BITS == 64
typedef unsigned long long liLimb;
typedef unsigned __int128 liDLimb;
# define LI_DIGITS_PER_LIMB 2
#elif LI_LIMB_BITS == 32
typedef unsigned int liLimb;
typedef unsigned long long liDLimb;
# define LI_DIGITS_PER_LIMB 1
#else
# error "LI_LIMB_BITS must be 64 or 32"
#endif
#define LI_LB LI_LIMB_BITS

/* Keeps a function with a large stack frame out of the one that calls it on a rare path. */
#if defined(__GNUC__)
# define LI_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
# define LI_NOINLINE __declspec(noinline)
#else
# define LI_NOINLINE
#endif
/* Puts a small function called from two places into both, as when it was one loop. */
#if defined(__GNUC__)
# define LI_ALWAYS_INLINE inline __attribute__((always_inline))
#elif defined(_MSC_VER)
# define LI_ALWAYS_INLINE __forceinline
#else
# define LI_ALWAYS_INLINE
#endif

/* The thresholds were measured on an Intel Xeon Gold 6238R (x86_64) with clang 18 -O2;
   the 32-bit limb ones on the same host with LI_LIMB_BITS=32.
   Karatsuba from this many limbs of the shorter operand on, schoolbook below. */
#if !defined(LI_KARATSUBA_LIMBS)
# if LI_LIMB_BITS == 64
#  define LI_KARATSUBA_LIMBS 24
# else
#  define LI_KARATSUBA_LIMBS 32
# endif
#endif
#if LI_KARATSUBA_LIMBS < 2
# error "LI_KARATSUBA_LIMBS must be at least 2"
#endif
/* The 32-bit multiply loop for products of at most this many digit pairs (64-bit limbs; a
   one-limb short operand streams instead).  With 32-bit limbs, below Karatsuba. */
#if !defined(LI_MUL_LOOP_DIGIT_PRODUCT)
# define LI_MUL_LOOP_DIGIT_PRODUCT 25
#endif
/* A square (the two operands the same digits) of at least LI_SQR_BASECASE_LIMBS limbs
   takes the squaring kernels: schoolbook squaring, and Karatsuba squaring from
   LI_SQR_KARATSUBA_LIMBS limbs on.  Smaller squares are multiplied as any product.
   Schoolbook squaring does half the limb products of schoolbook multiplication, so
   Karatsuba overtakes it at a larger size.  With 32-bit limbs, the threshold of the
   wasm build (node 25, emcc -O2): below 11 digits the 32-bit loop is as fast, and
   cheaper than comparing two copies of the digits. */
#if !defined(LI_SQR_BASECASE_LIMBS)
# if LI_LIMB_BITS == 64
#  define LI_SQR_BASECASE_LIMBS 3
# else
#  define LI_SQR_BASECASE_LIMBS 11
# endif
#endif
#if !defined(LI_SQR_KARATSUBA_LIMBS)
# if LI_LIMB_BITS == 64
#  define LI_SQR_KARATSUBA_LIMBS 44
# else
#  define LI_SQR_KARATSUBA_LIMBS 48
# endif
#endif
#if LI_SQR_KARATSUBA_LIMBS < 2 || LI_SQR_BASECASE_LIMBS < 1
# error "LI_SQR_KARATSUBA_LIMBS must be at least 2, LI_SQR_BASECASE_LIMBS at least 1"
#endif
/* The 32-bit division loop for quotients of at most this many digits by divisors of fewer
   than LI_DIV_LOOP_DIVISOR_DIGITS digits: it needs no reciprocal and no copies. */
#if !defined(LI_DIV_LOOP_QUOTIENT_DIGITS)
# if LI_LIMB_BITS == 64
#  define LI_DIV_LOOP_QUOTIENT_DIGITS 1
# else
#  define LI_DIV_LOOP_QUOTIENT_DIGITS 2
# endif
#endif
#if !defined(LI_DIV_LOOP_DIVISOR_DIGITS)
# define LI_DIV_LOOP_DIVISOR_DIGITS 24
#endif
/* Burnikel & Ziegler's recursive division when the divisor and the quotient both have at
   least this many limbs, and in its recursion down to this many; Knuth's algorithm D below. */
#if !defined(LI_BZ_LIMBS)
# if LI_LIMB_BITS == 64
#  define LI_BZ_LIMBS 48
# else
#  define LI_BZ_LIMBS 32
# endif
#endif
#if LI_BZ_LIMBS < 2
# error "LI_BZ_LIMBS must be at least 2"
#endif
/* ... and when the divisor has LI_BZ_LIMBS limbs and the quotient fewer, but at least this
   many, with at least this many more limbs in the divisor: algorithm D on the top of the
   divisor, then the product of the quotient with the rest of the divisor.  With 64-bit
   limbs that product takes Karatsuba from here; with 32-bit limbs even its schoolbook is
   faster than the multiply-and-subtract rows of algorithm D. */
#if !defined(LI_BZ_QUOTIENT_LIMBS)
# if LI_LIMB_BITS == 64
#  define LI_BZ_QUOTIENT_LIMBS 24
# else
#  define LI_BZ_QUOTIENT_LIMBS 12
# endif
#endif
#if LI_BZ_QUOTIENT_LIMBS < 1
# error "LI_BZ_QUOTIENT_LIMBS must be at least 1"
#endif
/* Montgomery multiplication: the 32-bit loop for moduli of fewer than LI_MONT_LOOP_DIGITS
   digits, which needs no copies; CIOS over limbs from there on; the full product then
   REDC from LI_MONT_MUL_LIMBS limbs on, where Karatsuba has made the product cheaper
   than its half of CIOS, and from LI_MONT_SQR_LIMBS for a square (the squaring kernels)
   or a product by an operand of at most half as many limbs.  With 64-bit limbs, 6
   digits rather than 5, where CIOS is 0.95 of the loop with clang but 1.11 with gcc and
   1.1-1.3 for a short operand.  With 32-bit limbs, the thresholds of the wasm build
   (emcc -m64 -sMEMORY64=2 -O2, node 25), where CIOS overtakes the loop later than on
   x86_64 (8 digits there). */
#if !defined(LI_MONT_LOOP_DIGITS)
# if LI_LIMB_BITS == 64
#  define LI_MONT_LOOP_DIGITS 6
# else
#  define LI_MONT_LOOP_DIGITS 12
# endif
#endif
#if !defined(LI_MONT_MUL_LIMBS)
# if LI_LIMB_BITS == 64
#  define LI_MONT_MUL_LIMBS 36
# else
#  define LI_MONT_MUL_LIMBS 72
# endif
#endif
#if !defined(LI_MONT_SQR_LIMBS)
# if LI_LIMB_BITS == 64
#  define LI_MONT_SQR_LIMBS 10
# else
#  define LI_MONT_SQR_LIMBS 12
# endif
#endif
#if LI_MONT_LOOP_DIGITS < 1 || LI_MONT_MUL_LIMBS < 1 || LI_MONT_SQR_LIMBS < 1
# error "LI_MONT_LOOP_DIGITS, LI_MONT_MUL_LIMBS and LI_MONT_SQR_LIMBS must be at least 1"
#endif

#if defined(LI_TUNABLE)
sqInt liKaratsubaLimbs = LI_KARATSUBA_LIMBS;
sqInt liMulLoopDigitProduct = LI_MUL_LOOP_DIGIT_PRODUCT;
sqInt liSqrBasecaseLimbs = LI_SQR_BASECASE_LIMBS;
sqInt liSqrKaratsubaLimbs = LI_SQR_KARATSUBA_LIMBS;
sqInt liDivLoopQuotientDigits = LI_DIV_LOOP_QUOTIENT_DIGITS;
sqInt liBZLimbs = LI_BZ_LIMBS;
sqInt liBZQuotientLimbs = LI_BZ_QUOTIENT_LIMBS;
sqInt liMontLoopDigits = LI_MONT_LOOP_DIGITS;
sqInt liMontMulLimbs = LI_MONT_MUL_LIMBS;
sqInt liMontSqrLimbs = LI_MONT_SQR_LIMBS;
#else
# define liKaratsubaLimbs LI_KARATSUBA_LIMBS
# define liMulLoopDigitProduct LI_MUL_LOOP_DIGIT_PRODUCT
# define liSqrBasecaseLimbs LI_SQR_BASECASE_LIMBS
# define liSqrKaratsubaLimbs LI_SQR_KARATSUBA_LIMBS
# define liDivLoopQuotientDigits LI_DIV_LOOP_QUOTIENT_DIGITS
# define liBZLimbs LI_BZ_LIMBS
# define liBZQuotientLimbs LI_BZ_QUOTIENT_LIMBS
# define liMontLoopDigits LI_MONT_LOOP_DIGITS
# define liMontMulLimbs LI_MONT_MUL_LIMBS
# define liMontSqrLimbs LI_MONT_SQR_LIMBS
#endif

/* Scratch limbs on the C stack; more are malloc'ed. */
#if !defined(LI_STACK_LIMBS)
# define LI_STACK_LIMBS (4096 / LI_DIGITS_PER_LIMB / 4)
#endif
#if !defined(LI_MALLOC)
# define LI_MALLOC malloc
# define LI_FREE free
#endif

#define DIGIT(x) ((unsigned int) SQ_SWAP_4_BYTES_IF_BIGENDIAN(x))

static sqInt
liLimbsFor(sqInt digits)
{
	return (digits + LI_DIGITS_PER_LIMB - 1) / LI_DIGITS_PER_LIMB;
}

/* Answer need scratch limbs: stackLimbs (LI_STACK_LIMBS of them) when they are enough, else
   malloc'ed ones, or 0 when the malloc fails or need limbs are more bytes than a size_t
   holds (with a 32-bit size_t, operands of a few hundred MB). */
static liLimb *
liScratch(sqInt need, liLimb *stackLimbs)
{
	if (need <= LI_STACK_LIMBS) {
		return stackLimbs;
	}
	if ((unsigned long long) need > (unsigned long long) (((size_t) -1) / sizeof(liLimb))) {
		return 0;
	}
	return (liLimb *) LI_MALLOC((size_t) need * sizeof(liLimb));
}


/*** The original 32-bit loops: for the smallest operands, and the fallback ***/

/* cDigitMultiply:len:with:len:into:len:, into result digits it zeroes first */
static void
liDigitMultiply32(unsigned int *pWordShort, sqInt shortLen, unsigned int *pWordLong, sqInt longLen,
		unsigned int *pWordRes, sqInt resLen)
{
	unsigned long long ab;
	unsigned int carry;
	unsigned int digit;
	sqInt i, j, k;

	for (i = 0; i < resLen; i += 1) {
		pWordRes[i] = 0;
	}
	if ((shortLen == 1) && ((pWordShort[0]) == 0)) {
		return;
	}
	if ((longLen == 1) && ((pWordLong[0]) == 0)) {
		return;
	}
	for (i = 0; i < shortLen; i += 1) {
		if (((digit = SQ_SWAP_4_BYTES_IF_BIGENDIAN(pWordShort[i]))) != 0) {
			k = i;
			carry = 0;
			for (j = 0; j < longLen; j += 1) {
				ab = SQ_SWAP_4_BYTES_IF_BIGENDIAN(pWordLong[j]);
				ab = ((ab * digit) + carry) + (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pWordRes[k]));
				carry = ab >> 32;
				pWordRes[k] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(ab & 0xFFFFFFFFU);
				k += 1;
			}
			if (k < resLen) {
				pWordRes[k] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(carry);
			}
		}
	}
}

/* cDigitDiv:len:rem:len:quo:len: */
static void
liDigitDiv32(unsigned int *pDiv, sqInt divLen, unsigned int *pRem, sqInt remLen, unsigned int *pQuo, sqInt quoLen)
{
	unsigned long long a, b, hi, lo, mul, q, r1r2, t;
	int cond;
	unsigned int dh, dnh, r3;
	sqInt dl, i, j, k, l;

	dl = divLen - 1;
	dh = SQ_SWAP_4_BYTES_IF_BIGENDIAN(pDiv[dl - 1]);
	dnh = (dl == 1) ? 0 : SQ_SWAP_4_BYTES_IF_BIGENDIAN(pDiv[dl - 2]);
	for (k = 1; k <= quoLen; k += 1) {
		j = (remLen + 1) - k;
		if ((SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRem[j - 1])) == dh) {
			q = 0xFFFFFFFFU;
		}
		else {
			r1r2 = SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRem[j - 1]);
			r1r2 = (r1r2 << 32) + (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRem[j - 2]));
			t = r1r2 % dh;
			q = r1r2 / dh;
			mul = q * dnh;
			hi = mul >> 32;
			lo = mul & 0xFFFFFFFFU;
			r3 = (j < 3) ? 0 : SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRem[j - 3]);
			while (1) {
				if ((t < hi) || ((t == hi) && (r3 < lo))) {
					q -= 1;
					if (hi == 0) {
						cond = 0;
					}
					else {
						if (lo < dnh) {
							hi -= 1;
							lo = (lo + 0x100000000LL) - dnh;
						}
						else {
							lo -= dnh;
						}
						cond = hi >= dh;
					}
				}
				else {
					cond = 0;
				}
				if (!cond)
					break;
				hi -= dh;
			}
		}
		l = j - dl;
		a = 0;
		for (i = 1; i <= divLen; i += 1) {
			hi = (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pDiv[i - 1])) * (q >> 32);
			lo = (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pDiv[i - 1])) * (q & 0xFFFFFFFFU);
			b = ((SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRem[l - 1])) - a) - (lo & 0xFFFFFFFFU);
			pRem[l - 1] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(b & 0xFFFFFFFFU);
			b = (b >> 32) | ((0 - (b >> 0x3F)) & 0xFFFFFFFF00000000ULL);
			a = (hi + (lo >> 32)) - b;
			l += 1;
		}
		if (a > 0) {
			q -= 1;
			l = j - dl;
			a = 0;
			for (i = 1; i <= divLen; i += 1) {
				a = ((a >> 32) + (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRem[l - 1]))) + (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pDiv[i - 1]));
				pRem[l - 1] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(a & 0xFFFFFFFFU);
				l += 1;
			}
		}
		pQuo[quoLen - k] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(((unsigned int) q));
	}
}

/* cDigitMontgomery:len:times:len:modulo:len:mInvModB:into:, adding into result digits
   that start out all zero */
static void
liDigitMontgomery32(unsigned int *pFirst, sqInt firstLen, unsigned int *pSecond, sqInt secondLen,
		unsigned int *pThird, sqInt thirdLen, unsigned int mInv, unsigned int *pRes)
{
	unsigned long long accum, accum2, accum3, u;
	unsigned int lastDigit;
	sqInt i, k, limit1, limit2, limit3;

	limit1 = firstLen - 1;
	limit2 = secondLen - 1;
	limit3 = thirdLen - 1;
	lastDigit = 0;
	for (i = 0; i <= limit1; i += 1) {
		accum3 = SQ_SWAP_4_BYTES_IF_BIGENDIAN(pFirst[i]);
		accum3 = (accum3 * (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pSecond[0]))) + (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRes[0]));
		u = (accum3 * mInv) & 0xFFFFFFFFU;
		accum2 = u * (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pThird[0]));
		accum = (accum2 & 0xFFFFFFFFU) + (accum3 & 0xFFFFFFFFU);
		accum = ((accum >> 32) + (accum2 >> 32)) + (accum3 >> 32);
		for (k = 1; k <= limit2; k += 1) {
			accum3 = SQ_SWAP_4_BYTES_IF_BIGENDIAN(pFirst[i]);
			accum3 = (accum3 * (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pSecond[k]))) + (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRes[k]));
			accum2 = u * (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pThird[k]));
			accum = (accum + (accum2 & 0xFFFFFFFFU)) + (accum3 & 0xFFFFFFFFU);
			pRes[k - 1] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(accum & 0xFFFFFFFFU);
			accum = ((accum >> 32) + (accum2 >> 32)) + (accum3 >> 32);
		}
		for (k = secondLen; k <= limit3; k += 1) {
			accum2 = u * (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pThird[k]));
			accum = (accum + (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRes[k]))) + (accum2 & 0xFFFFFFFFU);
			pRes[k - 1] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(accum & 0xFFFFFFFFU);
			accum = (accum >> 32) + (accum2 >> 32);
		}
		accum += lastDigit;
		pRes[limit3] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(accum & 0xFFFFFFFFU);
		lastDigit = accum >> 32;
	}
	for (i = firstLen; i <= limit3; i += 1) {
		accum = SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRes[0]);
		u = (accum * mInv) & 0xFFFFFFFFU;
		accum += u * (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pThird[0]));
		accum = accum >> 32;
		for (k = 1; k <= limit3; k += 1) {
			accum2 = u * (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pThird[k]));
			accum = (accum + (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRes[k]))) + (accum2 & 0xFFFFFFFFU);
			pRes[k - 1] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(accum & 0xFFFFFFFFU);
			accum = (accum >> 32) + (accum2 >> 32);
		}
		accum += lastDigit;
		pRes[limit3] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(accum & 0xFFFFFFFFU);
		lastDigit = accum >> 32;
	}
	/* cDigitCompare:with:len: answers 1 when the digits at pThird are the larger */
	k = 0;
	for (i = limit3; i >= 0; i -= 1) {
		if (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pThird[i]) != SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRes[i])) {
			k = SQ_SWAP_4_BYTES_IF_BIGENDIAN(pThird[i]) < SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRes[i]) ? -1 : 1;
			break;
		}
	}
	if (!((lastDigit == 0) && (k == 1))) {
		accum = 0;
		for (i = 0; i <= limit3; i += 1) {
			accum = (accum + (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pRes[i]))) - (SQ_SWAP_4_BYTES_IF_BIGENDIAN(pThird[i]));
			pRes[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(accum & 0xFFFFFFFFU);
			accum = 0 - (accum >> 0x3F);
		}
	}
}


/*** Digits <-> limbs ***/

/* dst[0 .. liLimbsFor(skip + digits)) := skip zero digits followed by the digits at src
   (skip is 0 or 1; 1 only with 64-bit limbs). */
static void
liLoad(liLimb *dst, const unsigned int *src, sqInt digits, sqInt skip)
{
	sqInt i;
#if LI_LIMB_BITS == 64
	sqInt n = skip + digits;
	if (skip == 0) {
		for (i = 0; i + 1 < n; i += 2) {
			dst[i / 2] = (liLimb) DIGIT(src[i]) | ((liLimb) DIGIT(src[i + 1]) << 32);
		}
		if (n & 1) {
			dst[n / 2] = DIGIT(src[n - 1]);
		}
	}
	else {
		dst[0] = n > 1 ? (liLimb) DIGIT(src[0]) << 32 : 0;
		for (i = 2; i + 1 < n; i += 2) {
			dst[i / 2] = (liLimb) DIGIT(src[i - 1]) | ((liLimb) DIGIT(src[i]) << 32);
		}
		if ((n & 1) && n > 1) {
			dst[n / 2] = DIGIT(src[n - 2]);
		}
	}
#else
	(void) skip;
	for (i = 0; i < digits; i += 1) {
		dst[i] = DIGIT(src[i]);
	}
#endif
}

/* dst[0 .. digits) := the digits skip, skip + 1, ... of the srcLimbs limbs at src, and
   zeros past their end. */
static void
liStore(unsigned int *dst, sqInt digits, const liLimb *src, sqInt srcLimbs, sqInt skip)
{
	sqInt i, have;

	have = srcLimbs * LI_DIGITS_PER_LIMB - skip;
	if (have > digits) {
		have = digits;
	}
	i = 0;
#if LI_LIMB_BITS == 64
	if (skip == 0) {
		for (; i + 1 < have; i += 2) {
			dst[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) src[i / 2]);
			dst[i + 1] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) (src[i / 2] >> 32));
		}
		if (i < have) {
			dst[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) src[i / 2]);
			i += 1;
		}
	}
	else if (have > 0) {
		dst[0] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) (src[0] >> 32));
		for (i = 1; i + 1 < have; i += 2) {
			dst[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) src[(i + 1) / 2]);
			dst[i + 1] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) (src[(i + 1) / 2] >> 32));
		}
		if (i < have) {
			dst[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) src[(i + 1) / 2]);
			i += 1;
		}
	}
#else
	for (; i < have; i += 1) {
		dst[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN(src[i + skip]);
	}
#endif
	for (; i < digits; i += 1) {
		dst[i] = 0;
	}
}


/*** Limb vector primitives ***/

/* r[0 .. n) := a * b, answer the high limb */
static liLimb
liMul1(liLimb *r, const liLimb *a, sqInt n, liLimb b)
{
	liLimb carry = 0;
	liDLimb t;
	sqInt i;

	for (i = 0; i < n; i += 1) {
		t = (liDLimb) a[i] * b + carry;
		r[i] = (liLimb) t;
		carry = (liLimb) (t >> LI_LB);
	}
	return carry;
}

/* r[0 .. n) += a * b, answer the carry limb */
static liLimb
liAddMul1(liLimb *r, const liLimb *a, sqInt n, liLimb b)
{
	liLimb carry = 0;
	liDLimb t;
	sqInt i;

	for (i = 0; i < n; i += 1) {
		t = (liDLimb) a[i] * b + r[i] + carry;
		r[i] = (liLimb) t;
		carry = (liLimb) (t >> LI_LB);
	}
	return carry;
}

/* r[0 .. n) -= a * b, answer the borrow limb */
static liLimb
liSubMul1(liLimb *r, const liLimb *a, sqInt n, liLimb b)
{
	liLimb carry = 0, pl, ri;
	liDLimb p;
	sqInt i;

	for (i = 0; i < n; i += 1) {
		p = (liDLimb) a[i] * b + carry;
		pl = (liLimb) p;
		ri = r[i];
		carry = (liLimb) (p >> LI_LB) + (ri < pl);
		r[i] = ri - pl;
	}
	return carry;
}

/* r[0 .. n) := a + b, answer the carry (r may be a or b) */
static liLimb
liAddN(liLimb *r, const liLimb *a, const liLimb *b, sqInt n)
{
	liLimb c = 0, s, t;
	sqInt i;

	for (i = 0; i < n; i += 1) {
		s = a[i] + c;
		c = s < c;
		t = s + b[i];
		c += t < s;
		r[i] = t;
	}
	return c;
}

/* r[0 .. n) := a - b, answer the borrow (r may be a or b) */
static liLimb
liSubN(liLimb *r, const liLimb *a, const liLimb *b, sqInt n)
{
	liLimb c = 0, ai, bi;
	sqInt i;

	for (i = 0; i < n; i += 1) {
		ai = a[i];
		bi = b[i] + c;
		c = bi < c;
		c += ai < bi;
		r[i] = ai - bi;
	}
	return c;
}

/* r[0 .. n) := a[0 .. n) + c, answer the carry (r may be a) */
static liLimb
liAdd1(liLimb *r, const liLimb *a, sqInt n, liLimb c)
{
	sqInt i;

	for (i = 0; i < n; i += 1) {
		r[i] = a[i] + c;
		c = r[i] < c;
	}
	return c;
}


/*** Multiplication ***/

static void liMul(liLimb *r, const liLimb *a, sqInt an, const liLimb *b, sqInt bn, liLimb *scratch);

/* The scratch limbs liMul(r, a, an, b, bn, scratch) uses; an >= bn >= 1. */
static sqInt
liMulScratch(sqInt an, sqInt bn)
{
	sqInt h, need, other;

	if (bn < liKaratsubaLimbs) {
		return 0;
	}
	if (bn <= (an + 1) / 2) {
		need = liMulScratch(bn, bn);
		if (an % bn != 0 && (other = liMulScratch(bn, an % bn)) > need) {
			need = other;
		}
		return 2 * bn + need;
	}
	h = (an + 1) / 2;
	need = liMulScratch(h, h);
	if ((other = liMulScratch(an - h, bn - h)) > need) {
		need = other;
	}
	if (2 * h + 1 > need) {
		need = 2 * h + 1;
	}
	return 4 * h + need;
}

/* r[0 .. an + bn) := a * b by schoolbook; an >= bn >= 1 */
static void
liMulBasecase(liLimb *r, const liLimb *a, sqInt an, const liLimb *b, sqInt bn)
{
	sqInt i;

	r[an] = liMul1(r, a, an, b[0]);
	for (i = 1; i < bn; i += 1) {
		r[an + i] = liAddMul1(r + i, a, an, b[i]);
	}
}

/* d[0 .. xn) := |x - y|, where y has yn <= xn limbs; answer whether x < y */
static int
liAbsDiff(liLimb *d, const liLimb *x, sqInt xn, const liLimb *y, sqInt yn)
{
	sqInt i;
	int less;

	for (i = xn - 1; i >= yn && x[i] == 0; i -= 1) ;
	if (i >= yn) {
		less = 0;
	}
	else {
		while (i >= 0 && x[i] == y[i]) {
			i -= 1;
		}
		less = i >= 0 && x[i] < y[i];
	}
	if (less) {
		/* then x[yn .. xn) is zero */
		liSubN(d, y, x, yn);
		for (i = yn; i < xn; i += 1) {
			d[i] = 0;
		}
	}
	else {
		liLimb c = liSubN(d, x, y, yn);
		for (i = yn; i < xn; i += 1) {
			d[i] = x[i] - c;
			c = x[i] < c;
		}
	}
	return less;
}

/* Karatsuba, bn > (an + 1) / 2: with h = (an + 1) / 2, a = a1 B^h + a0, b = b1 B^h + b0,
   a * b = z2 B^2h + (z0 + z2 - (a0 - a1)(b0 - b1)) B^h + z0, z0 = a0 b0, z2 = a1 b1 */
static void
liMulKaratsuba(liLimb *r, const liLimb *a, sqInt an, const liLimb *b, sqInt bn, liLimb *scratch)
{
	sqInt h = (an + 1) / 2, a1n = an - h, b1n = bn - h, z2n = a1n + b1n, tn;
	liLimb *da = scratch, *db = scratch + h, *zm = scratch + 2 * h, *t = scratch + 4 * h;
	liLimb c;
	int negA, negB;

	negA = liAbsDiff(da, a, h, a + h, a1n);
	negB = liAbsDiff(db, b, h, b + h, b1n);
	liMul(zm, da, h, db, h, scratch + 4 * h);
	liMul(r, a, h, b, h, scratch + 4 * h);
	liMul(r + 2 * h, a + h, a1n, b + h, b1n, scratch + 4 * h);

	/* t[0 .. 2h] := z0 + z2 -+ |a0 - a1| |b0 - b1|, the middle coefficient a0 b1 + a1 b0 */
	c = liAddN(t, r, r + 2 * h, z2n);
	t[2 * h] = liAdd1(t + z2n, r + z2n, 2 * h - z2n, c);
	if (negA == negB) {
		t[2 * h] -= liSubN(t, t, zm, 2 * h);
	}
	else {
		t[2 * h] += liAddN(t, t, zm, 2 * h);
	}

	/* r[h ..) += t; the product fits r, so the carry dies inside it (and when r has only
	   2h limbs from h on, t[2h] is zero) */
	tn = an + bn - h < 2 * h + 1 ? an + bn - h : 2 * h + 1;
	c = liAddN(r + h, r + h, t, tn);
	liAdd1(r + h + tn, r + h + tn, an + bn - h - tn, c);
}

/* bn <= (an + 1) / 2: the product of a, cut into pieces of bn limbs, with b */
static void
liMulUnbalanced(liLimb *r, const liLimb *a, sqInt an, const liLimb *b, sqInt bn, liLimb *scratch)
{
	liLimb *t = scratch, c;
	sqInt off, cn;

	liMul(r, a, bn, b, bn, scratch + 2 * bn);
	for (off = bn; off < an; off += bn) {
		cn = an - off < bn ? an - off : bn;
		if (cn == bn) {
			liMul(t, a + off, bn, b, bn, scratch + 2 * bn);
		}
		else {
			liMul(t, b, bn, a + off, cn, scratch + 2 * bn);
		}
		/* r[off .. off + bn) holds the top of the previous piece, r[off + bn ..) is new */
		c = liAddN(r + off, r + off, t, bn);
		liAdd1(r + off + bn, t + bn, cn, c);
	}
}

/* r[0 .. an + bn) := a * b; an >= bn >= 1; r overlaps neither a, b nor the
   liMulScratch(an, bn) limbs at scratch */
static void
liMul(liLimb *r, const liLimb *a, sqInt an, const liLimb *b, sqInt bn, liLimb *scratch)
{
	if (bn < liKaratsubaLimbs) {
		liMulBasecase(r, a, an, b, bn);
	}
	else if (bn <= (an + 1) / 2) {
		liMulUnbalanced(r, a, an, b, bn, scratch);
	}
	else {
		liMulKaratsuba(r, a, an, b, bn, scratch);
	}
}

/* The scratch limbs liSqr(r, a, n, scratch) uses; n >= 1. */
static sqInt
liSqrScratch(sqInt n)
{
	sqInt h, need, other;

	if (n < liSqrKaratsubaLimbs) {
		return 0;
	}
	h = (n + 1) / 2;
	need = liSqrScratch(h);
	if ((other = liSqrScratch(n - h)) > need) {
		need = other;
	}
	if (2 * h + 1 > need) {
		need = 2 * h + 1;
	}
	return 3 * h + need;
}

/* r[0 .. 2n) := a^2 by schoolbook, each cross product once: the sum of a_i a_j B^(i+j)
   over i < j, doubled by a one-bit shift, plus the squares a_i^2 B^2i on the diagonal;
   n (n + 1) / 2 limb products instead of n^2.  Menezes, van Oorschot & Vanstone,
   "Handbook of Applied Cryptography" (1996), algorithm 14.16, doubles each cross product
   as it goes; summing them first and doubling once, as GMP's mpn_sqr_basecase does, needs
   no three-limb accumulator.  n >= 1 */
static void
liSqrBasecase(liLimb *r, const liLimb *a, sqInt n)
{
	liLimb s = 0, c = 0, x0, x1;
	liDLimb p, t;
	sqInt i;

	/* r[1 .. 2n - 1) := the cross products, row i adding a_i a[i + 1 .. n) from limb 2i + 1 */
	r[0] = 0;
	r[2 * n - 1] = 0;
	if (n > 1) {
		r[n] = liMul1(r + 1, a + 1, n - 1, a[0]);
		for (i = 1; i < n - 1; i += 1) {
			r[n + i] = liAddMul1(r + 2 * i + 1, a + i + 1, n - i - 1, a[i]);
		}
	}
	/* r := 2 r + the diagonal, two limbs at a time: s is the bit shifted out of the limb
	   below, c the carry of the sum; both end at zero, as a^2 fits 2n limbs */
	for (i = 0; i < n; i += 1) {
		p = (liDLimb) a[i] * a[i];
		x0 = r[2 * i];
		x1 = r[2 * i + 1];
		t = (liDLimb) ((x0 << 1) | s) + (liLimb) p + c;
		r[2 * i] = (liLimb) t;
		t = (liDLimb) ((x1 << 1) | (x0 >> (LI_LB - 1))) + (liLimb) (p >> LI_LB) + (liLimb) (t >> LI_LB);
		r[2 * i + 1] = (liLimb) t;
		c = (liLimb) (t >> LI_LB);
		s = x1 >> (LI_LB - 1);
	}
}

static void liSqr(liLimb *r, const liLimb *a, sqInt n, liLimb *scratch);

/* Karatsuba squaring, n >= 2: with h = (n + 1) / 2 and a = a1 B^h + a0,
   a^2 = a1^2 B^2h + (a0^2 + a1^2 - (a0 - a1)^2) B^h + a0^2, three squares of at most h
   limbs; the middle coefficient 2 a0 a1 is never negative */
static void
liSqrKaratsuba(liLimb *r, const liLimb *a, sqInt n, liLimb *scratch)
{
	sqInt h = (n + 1) / 2, a1n = n - h, z2n = 2 * a1n, tn;
	liLimb *d = scratch, *zm = scratch + h, *t = scratch + 3 * h;
	liLimb c;

	liAbsDiff(d, a, h, a + h, a1n);
	liSqr(zm, d, h, scratch + 3 * h);
	liSqr(r, a, h, scratch + 3 * h);
	liSqr(r + 2 * h, a + h, a1n, scratch + 3 * h);

	/* t[0 .. 2h] := z0 + z2 - (a0 - a1)^2 */
	c = liAddN(t, r, r + 2 * h, z2n);
	t[2 * h] = liAdd1(t + z2n, r + z2n, 2 * h - z2n, c);
	t[2 * h] -= liSubN(t, t, zm, 2 * h);

	/* r[h ..) += t, as in liMulKaratsuba */
	tn = 2 * n - h < 2 * h + 1 ? 2 * n - h : 2 * h + 1;
	c = liAddN(r + h, r + h, t, tn);
	liAdd1(r + h + tn, r + h + tn, 2 * n - h - tn, c);
}

/* r[0 .. 2n) := a^2; n >= 1; r overlaps neither a nor the liSqrScratch(n) limbs at
   scratch.  Below liSqrBasecaseLimbs (inside Karatsuba only when the tests force its
   threshold down) the general schoolbook. */
static void
liSqr(liLimb *r, const liLimb *a, sqInt n, liLimb *scratch)
{
	if (n < liSqrBasecaseLimbs) {
		liMulBasecase(r, a, n, a, n);
	}
	else if (n < liSqrKaratsubaLimbs) {
		liSqrBasecase(r, a, n);
	}
	else {
		liSqrKaratsuba(r, a, n, scratch);
	}
}

#if LI_LIMB_BITS == 64
/* pRes[0 .. resLen) := the low resLen digits of the product of the aDigits digits at pA
   with the limb m: the short operand of most multiplications, with no scratch memory */
static void
liMulDigitsBy1(unsigned int *pRes, sqInt resLen, const unsigned int *pA, sqInt aDigits, liLimb m)
{
	liLimb carry = 0, x;
	liDLimb t;
	sqInt i, n;

	/* digits of a at or above resLen only reach product digits at or above resLen */
	n = aDigits < resLen ? aDigits : resLen;
	for (i = 0; i + 1 < n; i += 2) {
		x = (liLimb) DIGIT(pA[i]) | ((liLimb) DIGIT(pA[i + 1]) << 32);
		t = (liDLimb) x * m + carry;
		pRes[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) t);
		pRes[i + 1] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) ((liLimb) t >> 32));
		carry = (liLimb) (t >> 64);
	}
	if (i < n) {
		t = (liDLimb) DIGIT(pA[i]) * m + carry;
		pRes[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) t);
		carry = (liLimb) (t >> 32);	/* the product of n digits and a limb has n + 2 digits */
		i += 1;
	}
	if (i < resLen) {
		pRes[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) carry);
		i += 1;
	}
	if (i < resLen) {
		pRes[i] = SQ_SWAP_4_BYTES_IF_BIGENDIAN((unsigned int) (carry >> 32));
		i += 1;
	}
	for (; i < resLen; i += 1) {
		pRes[i] = 0;
	}
}
#endif

/* liDigitMultiply over limbs in scratch memory; aDigits >= bDigits > 0.  square: the
   digits at pB are those at pA, loaded once and squared. */
static void
liMulDigits(unsigned int *pA, sqInt aDigits, unsigned int *pB, sqInt bDigits, unsigned int *pRes, sqInt resLen,
		int square)
{
	liLimb stackLimbs[LI_STACK_LIMBS];
	liLimb *limbs, *a, *b, *r;
	sqInt an, bn, need;

	an = liLimbsFor(aDigits);
	bn = liLimbsFor(bDigits);
	need = square ? an + (an + an) + liSqrScratch(an) : an + bn + (an + bn) + liMulScratch(an, bn);
	limbs = liScratch(need, stackLimbs);
	if (limbs == 0) {
		liDigitMultiply32(pB, bDigits, pA, aDigits, pRes, resLen);
		return;
	}
	a = limbs;
	liLoad(a, pA, aDigits, 0);
	if (square) {
		r = a + an;
		liSqr(r, a, an, r + an + an);
	}
	else {
		b = a + an;
		r = b + bn;
		liLoad(b, pB, bDigits, 0);
		liMul(r, a, an, b, bn, r + an + bn);
	}
	liStore(pRes, resLen, r, an + bn, 0);
	if (limbs != stackLimbs) {
		LI_FREE(limbs);
	}
}

void
liDigitMultiply(unsigned int *pWordShort, sqInt shortLen, unsigned int *pWordLong, sqInt longLen,
		unsigned int *pWordRes, sqInt resLen)
{
	unsigned int *pA, *pB;
	sqInt aDigits, bDigits;
	int square;

	if (shortLen <= longLen) {
		pA = pWordLong; aDigits = longLen; pB = pWordShort; bDigits = shortLen;
	}
	else {
		pA = pWordShort; aDigits = shortLen; pB = pWordLong; bDigits = longLen;
	}
#if LI_LIMB_BITS == 64
	if (bDigits <= 2) {
		liMulDigitsBy1(pWordRes, resLen, pA, aDigits,
			bDigits == 0 ? 0 : bDigits == 1 ? (liLimb) DIGIT(pB[0]) : (liLimb) DIGIT(pB[0]) | ((liLimb) DIGIT(pB[1]) << 32));
		return;
	}
	if (aDigits * bDigits <= liMulLoopDigitProduct) {
		liDigitMultiply32(pWordShort, shortLen, pWordLong, longLen, pWordRes, resLen);
		return;
	}
#endif
	/* x * x passes the same digits twice; equal digits at two places square too.  Unequal
	   operands nearly always differ in their lowest digit, which is compared first, so
	   that they pay no call; otherwise memcmp reads at most the 2 x aDigits digits, a few
	   ns at worst where the square saves at least 10% of a product of 3 limbs. */
	square = aDigits == bDigits && liLimbsFor(aDigits) >= liSqrBasecaseLimbs
		&& (pA == pB
			|| (pA[0] == pB[0] && memcmp(pA + 1, pB + 1, (size_t) (aDigits - 1) * sizeof(unsigned int)) == 0));
#if LI_LIMB_BITS == 32
	/* below Karatsuba, the 32-bit loop needs no scratch and is as fast as schoolbook */
	if (!square && bDigits < liKaratsubaLimbs) {
		liDigitMultiply32(pWordShort, shortLen, pWordLong, longLen, pWordRes, resLen);
		return;
	}
#endif
	liMulDigits(pA, aDigits, pB, bDigits, pWordRes, resLen, square);
}


/*** Division ***/

#if LI_LIMB_BITS == 64
/* floor((2^19 - 3 * 2^8) / d9) for d9 = 256 .. 511 */
static const unsigned short liReciprocalTable[256] = {
	2045, 2037, 2029, 2021, 2013, 2005, 1998, 1990, 1983, 1975, 1968, 1960, 1953, 1946, 1938, 1931,
	1924, 1917, 1910, 1903, 1896, 1889, 1883, 1876, 1869, 1863, 1856, 1849, 1843, 1836, 1830, 1824,
	1817, 1811, 1805, 1799, 1792, 1786, 1780, 1774, 1768, 1762, 1756, 1750, 1745, 1739, 1733, 1727,
	1722, 1716, 1710, 1705, 1699, 1694, 1688, 1683, 1677, 1672, 1667, 1661, 1656, 1651, 1646, 1641,
	1636, 1630, 1625, 1620, 1615, 1610, 1605, 1600, 1596, 1591, 1586, 1581, 1576, 1572, 1567, 1562,
	1558, 1553, 1548, 1544, 1539, 1535, 1530, 1526, 1521, 1517, 1513, 1508, 1504, 1500, 1495, 1491,
	1487, 1483, 1478, 1474, 1470, 1466, 1462, 1458, 1454, 1450, 1446, 1442, 1438, 1434, 1430, 1426,
	1422, 1418, 1414, 1411, 1407, 1403, 1399, 1396, 1392, 1388, 1384, 1381, 1377, 1374, 1370, 1366,
	1363, 1359, 1356, 1352, 1349, 1345, 1342, 1338, 1335, 1332, 1328, 1325, 1322, 1318, 1315, 1312,
	1308, 1305, 1302, 1299, 1295, 1292, 1289, 1286, 1283, 1280, 1276, 1273, 1270, 1267, 1264, 1261,
	1258, 1255, 1252, 1249, 1246, 1243, 1240, 1237, 1234, 1231, 1228, 1226, 1223, 1220, 1217, 1214,
	1211, 1209, 1206, 1203, 1200, 1197, 1195, 1192, 1189, 1187, 1184, 1181, 1179, 1176, 1173, 1171,
	1168, 1165, 1163, 1160, 1158, 1155, 1153, 1150, 1148, 1145, 1143, 1140, 1138, 1135, 1133, 1130,
	1128, 1125, 1123, 1121, 1118, 1116, 1113, 1111, 1109, 1106, 1104, 1102, 1099, 1097, 1095, 1092,
	1090, 1088, 1086, 1083, 1081, 1079, 1077, 1074, 1072, 1070, 1068, 1066, 1064, 1061, 1059, 1057,
	1055, 1053, 1051, 1049, 1047, 1044, 1042, 1040, 1038, 1036, 1034, 1032, 1030, 1028, 1026, 1024
};

/* floor((B^2 - 1) / d) - B for a normalized d (top bit set), B = 2^64, with no division:
   Moller & Granlund, "Improved division by invariant integers", IEEE Trans. Computers 60
   (2011), algorithm 2 (a table lookup and three Newton steps).  A 128-bit division calls a
   runtime routine that costs five times as much. */
static liLimb
liReciprocal(liLimb d)
{
	liLimb d0 = d & 1, d40 = (d >> 24) + 1, d63 = (d >> 1) + d0, v0, v1, v2, v3, e;

	v0 = liReciprocalTable[(d >> 55) - 256];
	v1 = (v0 << 11) - ((v0 * v0 * d40) >> 40) - 1;
	v2 = (v1 << 13) + ((v1 * ((1ULL << 60) - v1 * d40)) >> 47);
	e = ((v2 >> 1) & (0 - d0)) - v2 * d63;
	v3 = (v2 << 31) + (liLimb) (((liDLimb) v2 * e) >> 65);
	return v3 - (liLimb) ((((liDLimb) v3 * d) + d) >> 64) - d;
}
#else
/* floor((B^2 - 1) / d) - B for a normalized d (top bit set), B = 2^32 */
static liLimb
liReciprocal(liLimb d)
{
	return (liLimb) (((((liDLimb) ~d) << LI_LB) | (liLimb) ~(liLimb) 0) / d);
}
#endif

/* Answer floor((nh B + nl) / d) and store the remainder at *pr; nh < d, d normalized,
   di = liReciprocal(d).  Moller & Granlund, "Improved division by invariant integers",
   IEEE Trans. Computers 60 (2011), algorithm 4. */
static liLimb
liDiv2by1(liLimb *pr, liLimb nh, liLimb nl, liLimb d, liLimb di)
{
	liDLimb p = (liDLimb) nh * di + ((((liDLimb) nh) << LI_LB) | nl);
	liLimb q = (liLimb) (p >> LI_LB) + 1, q0 = (liLimb) p, r;

	r = nl - q * d;
	if (r > q0) {
		q -= 1;
		r += d;
	}
	if (r >= d) {
		q += 1;
		r -= d;
	}
	*pr = r;
	return q;
}

/* Knuth's algorithm D.  v has vn < un limbs and its top bit set; u has un limbs, its top
   vn limbs below v (as when u[un - 1] < v[vn - 1]), so that the quotient has un - vn
   limbs.  Store them at q, leave the remainder in u[0 .. vn) and zeros in u[vn .. un). */
static void
liDivRem(liLimb *q, liLimb *u, sqInt un, const liLimb *v, sqInt vn)
{
	liLimb v1 = v[vn - 1], v0, di = liReciprocal(v1), u2, u1, u0, qhat, rhat, borrow, r;
	sqInt j;

	if (vn == 1) {
		r = u[un - 1];
		u[un - 1] = 0;
		for (j = un - 2; j >= 0; j -= 1) {
			q[j] = liDiv2by1(&r, r, u[j], v1, di);
			u[j] = 0;
		}
		u[0] = r;
		return;
	}
	v0 = v[vn - 2];
	for (j = un - vn - 1; j >= 0; j -= 1) {
		u2 = u[j + vn];
		u1 = u[j + vn - 1];
		u0 = u[j + vn - 2];
		if (u2 >= v1) {
			/* u2 = v1: the quotient limb is B - 1 or B - 2 (v1 >= B / 2) */
			qhat = ~(liLimb) 0;
		}
		else {
			qhat = liDiv2by1(&rhat, u2, u1, v1, di);
			/* Knuth's test with the next divisor limb: afterwards qhat is exact or one too large */
			while ((liDLimb) qhat * v0 > ((((liDLimb) rhat) << LI_LB) | u0)) {
				qhat -= 1;
				rhat += v1;
				if (rhat < v1) {
					break;
				}
			}
		}
		borrow = liSubMul1(u + j, v, vn, qhat);
		if (u2 < borrow) {
			/* qhat was one too large: add v back */
			qhat -= 1;
			liAddN(u + j, u + j, v, vn);
		}
		u[j + vn] = 0;
		q[j] = qhat;
	}
}

/* Divide-and-conquer division: Burnikel & Ziegler, "Fast recursive division", MPI-I-98-1-022
   (1998), in the shape of GMP's mpn_dcpi1_div_qr_n and mpn_dcpi1_div_qr: the divisor is
   cut into uneven halves instead of being padded to a block size times a power of two,
   and Knuth's algorithm D divides below liBZLimbs.  Each half of a quotient is one D3n2n
   step: the top 2k limbs of the partial remainder divided (recursively: D2n1n) by the top
   k limbs of the divisor, then the product of that quotient with the rest of the divisor
   subtracted (liMul, Karatsuba), then the divisor added back while the remainder is
   negative.  The estimate from the top k limbs of a normalized divisor is never too small
   and at most 2 too large, so there are at most two add-backs: Knuth's theorem 4.3.1B with
   the base B^k, whose proof holds without its clamp of the estimate to B^k - 1 (the
   recursion does not clamp: a block's estimate may reach B^k), because the top k limbs of
   the partial remainder never exceed the divisor's.  With V = V1 B^m + V0 (V1 its top k
   limbs, B^k / 2 <= V1, V0 < B^m) and A = A1 B^m + A0 with A1 < (V1 + 1) B^k, the
   estimate floor(A1 / V1) exceeds floor(A / V) by less than 1 + A1 V0 / (V1 V) < 1 + B^k / V1
   <= 3.  The cost is a small multiple of a multiplication, against Knuth's quadratic loop. */

/* Tests count the add-backs: LI_DIV_ADDBACK(step, k) runs before the k-th one of a step */
#if !defined(LI_DIV_ADDBACK)
# define LI_DIV_ADDBACK(step, k) ((void) (k))
#endif

/* Answer -1, 0 or 1 as a[0 .. n) is below, equal to or above b[0 .. n) */
static int
liCmp(const liLimb *a, const liLimb *b, sqInt n)
{
	sqInt i;

	for (i = n - 1; i >= 0; i -= 1) {
		if (a[i] != b[i]) {
			return a[i] < b[i] ? -1 : 1;
		}
	}
	return 0;
}

/* r[0 .. n) := a[0 .. n) - c, answer the borrow (r may be a) */
static liLimb
liSub1(liLimb *r, const liLimb *a, sqInt n, liLimb c)
{
	liLimb ai;
	sqInt i;

	for (i = 0; i < n; i += 1) {
		ai = a[i];
		r[i] = ai - c;
		c = ai < c;
	}
	return c;
}

/* The scratch limbs liDivRem2n(q, u, v, n, scratch) uses */
static sqInt
liDivRem2nScratch(sqInt n)
{
	sqInt lo = n / 2, hi = n - lo, need, other;

	if (n < liBZLimbs) {
		return 0;
	}
	/* the product of a half quotient and a half divisor, and liMul's scratch above it;
	   the recursive divisions run before it, in the same limbs */
	need = n + liMulScratch(hi, lo);
	if ((other = liDivRem2nScratch(hi)) > need) {
		need = other;
	}
	if ((other = liDivRem2nScratch(lo)) > need) {
		need = other;
	}
	return need;
}

/* Divide the 2n limbs at u by the n limbs at v (top bit set): store the low n limbs of
   the quotient at q and answer its limb n (0 or 1), leave the remainder in u[0 .. n) and
   zeros in u[n .. 2n).  Burnikel & Ziegler's D2n1n (GMP's mpn_dcpi1_div_qr_n): with
   n = hi + lo, hi = lo or lo + 1, the quotient limbs q[lo .. n) from u[lo .. 2n), then
   q[0 .. lo) from the remainder and u[0 .. lo), each one D3n2n step.  Below liBZLimbs,
   Knuth's algorithm D, after subtracting v once if the top n limbs of u reach it. */
static liLimb
liDivRem2n(liLimb *q, liLimb *u, const liLimb *v, sqInt n, liLimb *scratch)
{
	sqInt lo = n / 2, hi = n - lo, k;
	liLimb qh, ql, cy, *t = scratch;

	if (n < liBZLimbs) {
		qh = liCmp(u + n, v, n) >= 0;
		if (qh) {
			liSubN(u + n, u + n, v, n);
		}
		liDivRem(q, u, 2 * n, v, n);
		return qh;
	}

	/* q[lo .. n) (and qh): u[2lo .. 2n) by v[lo .. n), leaving the remainder in
	   u[2lo .. n + lo); then u[lo .. n + lo) -= q[lo .. n) v[0 .. lo) */
	qh = liDivRem2n(q + lo, u + 2 * lo, v + lo, hi, scratch);
	liMul(t, q + lo, hi, v, lo, t + n);
	cy = liSubN(u + lo, u + lo, t, n);
	if (qh) {
		cy += liSubN(u + n, u + n, v, lo);
	}
	for (k = 1; cy != 0; k += 1) {
		LI_DIV_ADDBACK(0, k);
		qh -= liSub1(q + lo, q + lo, hi, 1);
		cy -= liAddN(u + lo, u + lo, v, n);
	}

	/* q[0 .. lo): u[hi .. n + lo) by v[hi .. n), leaving the remainder in u[hi .. n);
	   then u[0 .. n) -= q[0 .. lo) v[0 .. hi); the quotient is below B^lo */
	ql = liDivRem2n(q, u + hi, v + hi, lo, scratch);
	liMul(t, v, hi, q, lo, t + n);
	cy = liSubN(u, u, t, n);
	if (ql) {
		cy += liSubN(u + lo, u + lo, v, hi);
	}
	for (k = 1; cy != 0; k += 1) {
		LI_DIV_ADDBACK(1, k);
		liSub1(q, q, lo, 1);
		cy -= liAddN(u, u, v, n);
	}
	return qh;
}

/* The scratch limbs liDivRemBZ(q, u, vn + qn, v, vn, scratch) uses */
static sqInt
liDivRemBZScratch(sqInt qn, sqInt vn)
{
	sqInt qb = qn % vn == 0 ? vn : qn % vn, big, need, other;

	need = liDivRem2nScratch(qb);
	if (qb < vn) {
		big = qb > vn - qb ? qb : vn - qb;
		if ((other = vn + liMulScratch(big, vn - big)) > need) {
			need = other;
		}
	}
	if (qn > qb && (other = liDivRem2nScratch(vn)) > need) {
		need = other;
	}
	return need;
}

/* Burnikel & Ziegler's division with the contract of liDivRem, and the
   liDivRemBZScratch(un - vn, vn) limbs at scratch.  The quotient is cut into blocks of
   vn limbs from the bottom and computed top block first (GMP's mpn_dcpi1_div_qr).  The
   top block has qb = 1 .. vn limbs: a D3n2n step with the top 2qb limbs of u and the
   top qb limbs of v (a quotient shorter than v needs no more of it for its estimate),
   then the rest of v.  Every other block divides 2vn limbs of the partial remainder by
   v (D2n1n), whose top vn limbs are the previous remainder, below v. */
static void
liDivRemBZ(liLimb *q, liLimb *u, sqInt un, const liLimb *v, sqInt vn, liLimb *scratch)
{
	sqInt qn = un - vn, qb, j, k;
	liLimb qh, cy;

	qb = qn % vn == 0 ? vn : qn % vn;
	j = qn - qb;
	/* q[j .. qn) (and qh): u[j + vn - qb .. un) by v[vn - qb .. vn), leaving the
	   remainder in u[j + vn - qb .. j + vn); then u[j .. j + vn) -= q[j .. qn) v[0 .. vn - qb) */
	qh = liDivRem2n(q + j, u + j + vn - qb, v + vn - qb, qb, scratch);
	if (qb < vn) {
		if (qb >= vn - qb) {
			liMul(scratch, q + j, qb, v, vn - qb, scratch + vn);
		}
		else {
			liMul(scratch, v, vn - qb, q + j, qb, scratch + vn);
		}
		cy = liSubN(u + j, u + j, scratch, vn);
		if (qh) {
			/* the top qb limbs of u reached those of v: possible with liDivRem's contract,
			   not through liDigitDiv, whose dividend's top limb is below the divisor's */
			cy += liSubN(u + j + qb, u + j + qb, v, vn - qb);
		}
		for (k = 1; cy != 0; k += 1) {
			LI_DIV_ADDBACK(2, k);
			qh -= liSub1(q + j, q + j, qb, 1);
			cy -= liAddN(u + j, u + j, v, vn);
		}
	}
	/* qh is 0 here: the top vn limbs of u were below v */
	for (j -= vn; j >= 0; j -= vn) {
		liDivRem2n(q + j, u + j, v, vn, scratch);
	}
}

/* Whether u of un limbs divided by v of vn limbs goes through Burnikel & Ziegler: when both
   the divisor and the quotient have liBZLimbs limbs, or the divisor liBZLimbs and the
   quotient liBZQuotientLimbs, with the divisor at least liBZQuotientLimbs longer */
static int
liUseBZ(sqInt un, sqInt vn)
{
	return vn >= liBZLimbs
		&& (un - vn >= liBZLimbs || (un - vn >= liBZQuotientLimbs && vn - (un - vn) >= liBZQuotientLimbs));
}

void
liDigitDiv(unsigned int *pDiv, sqInt divLen, unsigned int *pRem, sqInt remLen, unsigned int *pQuo, sqInt quoLen)
{
	liLimb stackLimbs[LI_STACK_LIMBS];
	liLimb *limbs, *u, *v, *q;
	sqInt dl, skip, un, vn, need, bz;

	dl = divLen - 1;
	if (!(dl >= 1 && quoLen >= 1 && quoLen == remLen - divLen + 1
		 && pDiv[dl] == 0
		 && (DIGIT(pDiv[dl - 1]) & 0x80000000U) != 0
		 && DIGIT(pRem[remLen - 1]) < DIGIT(pDiv[dl - 1]))) {
		/* not the shape the plugin prepares: the loop it replaces answers whatever it answers */
		liDigitDiv32(pDiv, divLen, pRem, remLen, pQuo, quoLen);
		return;
	}
	if (quoLen <= liDivLoopQuotientDigits && dl < LI_DIV_LOOP_DIVISOR_DIGITS) {
		liDigitDiv32(pDiv, divLen, pRem, remLen, pQuo, quoLen);
		return;
	}
	/* With 64-bit limbs, an odd divisor digit count gets one more zero digit below both
	   operands, so that the top limb of the divisor has its top bit set: the quotient is
	   the same, the remainder is one digit higher.  The top limb of the dividend is below
	   that of the divisor, as its top digit is below the divisor's (checked above). */
	skip = LI_DIGITS_PER_LIMB == 2 ? dl & 1 : 0;
	vn = liLimbsFor(dl + skip);
	un = liLimbsFor(remLen + skip);
	need = vn + un + (un - vn);
	bz = liUseBZ(un, vn);
	if (bz) {
		need += liDivRemBZScratch(un - vn, vn);
	}
	limbs = liScratch(need, stackLimbs);
	if (limbs == 0) {
		liDigitDiv32(pDiv, divLen, pRem, remLen, pQuo, quoLen);
		return;
	}
	v = limbs;
	u = v + vn;
	q = u + un;
	liLoad(v, pDiv, dl, skip);
	liLoad(u, pRem, remLen, skip);
	if (bz) {
		liDivRemBZ(q, u, un, v, vn, q + (un - vn));
	}
	else {
		liDivRem(q, u, un, v, vn);
	}
	liStore(pQuo, quoLen, q, un - vn, 0);
	liStore(pRem, remLen, u, vn, skip);
	if (limbs != stackLimbs) {
		LI_FREE(limbs);
	}
}


/*** Montgomery multiplication ***/

/* With B = 2^LI_LB, a, b and m of n limbs, m odd and mInv = -1/m mod B, both functions
   below compute T = (a b + U m) / B^n, where U < B^n is the one value that makes
   a b + U m a multiple of B^n (U = -a b / m mod B^n); as a, b < B^n and m < B^n,
   T < B^n + m < 2 B^n, which t[0 .. n] holds. */

/* t[0 .. n] := T by Coarsely Integrated Operand Scanning (Koc, Acar & Kaliski,
   "Analyzing and comparing Montgomery multiplication algorithms", IEEE Micro 16(3),
   1996): for each limb a_i, t := (t + a_i b + u m) / B with u = (t_0 + a_i b_0) mInv
   mod B, which clears the low limb; the two products in one pass, with a carry each.
   a has n limbs, b has bn <= n (the limbs above are zero); t overlaps none of a, b, m.
   (Two limbs of a per pass, four products, measured no faster.) */
static void
liMontMul(liLimb *t, const liLimb *a, const liLimb *b, sqInt bn, const liLimb *m, sqInt n, liLimb mInv)
{
	liLimb ai, u, c1, c2;
	liDLimb x, y;
	sqInt i, j;

	for (j = 0; j <= n; j += 1) {
		t[j] = 0;
	}
	for (i = 0; i < n; i += 1) {
		ai = a[i];
		x = (liDLimb) ai * b[0] + t[0];
		u = (liLimb) x * mInv;
		y = (liDLimb) u * m[0] + (liLimb) x;
		c1 = (liLimb) (x >> LI_LB);
		c2 = (liLimb) (y >> LI_LB);
		for (j = 1; j < bn; j += 1) {
			x = (liDLimb) ai * b[j] + t[j] + c1;
			y = (liDLimb) u * m[j] + (liLimb) x + c2;
			c1 = (liLimb) (x >> LI_LB);
			c2 = (liLimb) (y >> LI_LB);
			t[j - 1] = (liLimb) y;
		}
		for (; j < n; j += 1) {
			x = (liDLimb) t[j] + c1;
			y = (liDLimb) u * m[j] + (liLimb) x + c2;
			c1 = (liLimb) (x >> LI_LB);
			c2 = (liLimb) (y >> LI_LB);
			t[j - 1] = (liLimb) y;
		}
		/* t < 2 B^n before and after (t + a_i b + u m < 2 B^n + 2 (B - 1) B^n), so this
		   sum is below 2 B */
		x = (liDLimb) t[n] + c1 + c2;
		t[n - 1] = (liLimb) x;
		t[n] = (liLimb) (x >> LI_LB);
	}
}

/* t[0 .. n] := (P + U m) / B^n for the 2n limbs P at p, which it overwrites, P < B^2n,
   with a zero limb p[2n] above them; the same T when P = a b.  Montgomery's REDC
   ("Modular multiplication without trial division", Math. Comp. 44 (1985)): rows u m,
   each clearing the lowest limb left, two rows in each pass over m as CIOS does the
   product and the reduction (and GMP's mpn_redc_2): u0 clears p[i], u1 then p[i + 1].
   The carry out of a pass goes into p[i + n + 1] and up: P + U m < 2 B^2n. */
static void
liMontRedc(liLimb *t, liLimb *p, const liLimb *m, sqInt n, liLimb mInv)
{
	liLimb u0, u1, c1, c2, c, *r;
	liDLimb x, y;
	sqInt i, j;

	for (i = 0; i + 1 < n; i += 2) {
		r = p + i;
		u0 = r[0] * mInv;
		x = (liDLimb) u0 * m[0] + r[0];
		x = (liDLimb) u0 * m[1] + r[1] + (liLimb) (x >> LI_LB);
		u1 = (liLimb) x * mInv;
		y = (liDLimb) u1 * m[0] + (liLimb) x;
		c1 = (liLimb) (x >> LI_LB);
		c2 = (liLimb) (y >> LI_LB);
		/* r[j] += u0 m[j] + u1 m[j - 1], the carries of the two rows apart */
		for (j = 2; j < n; j += 1) {
			x = (liDLimb) u0 * m[j] + r[j] + c1;
			y = (liDLimb) u1 * m[j - 1] + (liLimb) x + c2;
			c1 = (liLimb) (x >> LI_LB);
			c2 = (liLimb) (y >> LI_LB);
			r[j] = (liLimb) y;
		}
		x = (liDLimb) r[n] + c1;
		y = (liDLimb) u1 * m[n - 1] + (liLimb) x + c2;
		r[n] = (liLimb) y;
		/* the carry out of r[0 .. n] is at most B, as (u0 + u1 B) m + r[0 .. n] is below
		   B^(n + 2) + B^(n + 1); with r[n + 1], below 2 B */
		x = (liDLimb) (liLimb) (y >> LI_LB) + (liLimb) (x >> LI_LB) + r[n + 1];
		r[n + 1] = (liLimb) x;
		c = (liLimb) (x >> LI_LB);
		for (j = n + 2; c != 0; j += 1) {
			r[j] += c;
			c = r[j] < c;
		}
	}
	if (i < n) {
		/* the last row of an odd n */
		r = p + i;
		c = liAddMul1(r, m, n, r[0] * mInv);
		for (j = n; c != 0; j += 1) {
			r[j] += c;
			c = r[j] < c;
		}
	}
	memmove(t, p + n, (size_t) (n + 1) * sizeof(liLimb));
}

/* liDigitMontgomery over limbs in scratch memory, for mInv = -1/m mod 2^32 and the shapes
   the plugin passes; answers 0, pRes untouched, when the scratch cannot be allocated.  Kept
   out of liDigitMontgomery, whose calls on small moduli then run the loop with no scratch
   frame and no further call. */
static LI_NOINLINE int
liMontDigits(unsigned int *pFirst, sqInt firstLen, unsigned int *pSecond, sqInt secondLen,
		unsigned int *pThird, sqInt thirdLen, unsigned int mInv, unsigned int *pRes)
{
	liLimb stackLimbs[LI_STACK_LIMBS];
	liLimb *limbs, *a, *b, *m, *t, mInvL;
	unsigned int *pSwap;
	sqInt n, an, bn, skip, need, i, lSwap;
	int square, redc;

	if (firstLen == 0) {
		/* a b = 0, so U = 0 and T = 0, below m */
		for (i = 0; i < thirdLen; i += 1) {
			pRes[i] = 0;
		}
		return 1;
	}
	if (firstLen < secondLen) {
		/* a b = b a, and T is one value: a is the longer operand, which CIOS scans (the
		   limbs of b above its own are zero, and its second pass skips their products) */
		pSwap = pFirst; pFirst = pSecond; pSecond = pSwap;
		lSwap = firstLen; firstLen = secondLen; secondLen = lSwap;
	}
	/* T for the n = thirdLen digits is (a b + U m) / 2^(32 thirdLen).  With 64-bit limbs and
	   an odd thirdLen, 2^(32 thirdLen) is not a power of B: a is taken one digit higher,
	   as a 2^32, and T is the same, from n = (thirdLen + 1) / 2 limbs:
	   (a 2^32 b + U' m) / B^n = (a b + U m) / 2^(32 thirdLen) with U' = U 2^32, the one
	   value below B^n that makes the sum a multiple of B^n. */
	skip = LI_DIGITS_PER_LIMB == 2 ? thirdLen & 1 : 0;
	n = liLimbsFor(thirdLen);
	an = liLimbsFor(firstLen);
	bn = liLimbsFor(secondLen);
	/* the full product, and REDC, from liMontMulLimbs limbs on, where Karatsuba makes the
	   product cheaper than its half of CIOS; from liMontSqrLimbs when the product costs
	   at most about half of a full one: a square (x * x, as modular exponentiation does
	   it mostly), or b at most half as long as m, rounded up (as the image's first and
	   last products of an exponentiation, by a small base and by 1) */
	square = n >= liMontSqrLimbs && firstLen == secondLen
		&& (pFirst == pSecond
			|| (pFirst[0] == pSecond[0] && memcmp(pFirst + 1, pSecond + 1, (size_t) (firstLen - 1) * sizeof(unsigned int)) == 0));
	redc = square || n >= liMontMulLimbs || (n >= liMontSqrLimbs && 2 * bn <= n + 1);
	need = redc
		? n + an + (square ? 0 : bn) + (2 * n + 1) + (square ? liSqrScratch(an) : liMulScratch(an, bn))
		: n + n + bn + (n + 1);
	limbs = liScratch(need, stackLimbs);
	if (limbs == 0) {
		return 0;
	}
	m = limbs;
	liLoad(m, pThird, thirdLen, 0);
#if LI_LIMB_BITS == 64
	/* -1/m mod 2^64 from -1/m mod 2^32 by one Newton step: if v m = 1 mod 2^32, then
	   v (2 - v m) m = 1 - (v m - 1)^2 = 1 mod 2^64; with v = -mInv, -v (2 - v m) is
	   mInv (2 + mInv m) */
	mInvL = (liLimb) mInv * (2 + m[0] * (liLimb) mInv);
#else
	mInvL = mInv;
#endif
	a = m + n;
	if (redc) {
		b = square ? a : a + an;
		t = a + an + (square ? 0 : bn);
		liLoad(a, pFirst, firstLen, 0);
		if (square) {
			liSqr(t, a, an, t + 2 * n + 1);
		}
		else {
			liLoad(b, pSecond, secondLen, 0);
			liMul(t, a, an, b, bn, t + 2 * n + 1);
		}
		for (i = an + bn; i <= 2 * n; i += 1) {
			t[i] = 0;
		}
#if LI_LIMB_BITS == 64
		if (skip) {
			/* a b 2^32 < 2^(64 thirdLen + 32) fits the 2n limbs */
			for (i = 2 * n - 1; i > 0; i -= 1) {
				t[i] = (t[i] << 32) | (t[i - 1] >> 32);
			}
			t[0] <<= 32;
		}
#endif
		liMontRedc(t, t, m, n, mInvL);
	}
	else {
		b = a + n;
		t = b + bn;
		liLoad(a, pFirst, firstLen, skip);
		for (i = liLimbsFor(firstLen + skip); i < n; i += 1) {
			a[i] = 0;
		}
		liLoad(b, pSecond, secondLen, 0);
		liMontMul(t, a, b, bn, m, n, mInvL);
	}
	/* T - m when T >= m, as the loop: it subtracts m once (T may be 2m or more when a or
	   b is not below m), and keeps thirdLen digits, dropping the borrow */
	if (t[n] != 0 || liCmp(t, m, n) >= 0) {
		liSubN(t, t, m, n);
	}
	liStore(pRes, thirdLen, t, n, 0);
	if (limbs != stackLimbs) {
		LI_FREE(limbs);
	}
	return 1;
}

void
liDigitMontgomery(unsigned int *pFirst, sqInt firstLen, unsigned int *pSecond, sqInt secondLen,
		unsigned int *pThird, sqInt thirdLen, unsigned int mInv, unsigned int *pRes)
{
	/* With mInv = -1/m mod 2^32 (so m is odd), T = (a b + U m) / 2^(32 thirdLen) is one
	   value, whatever the steps that compute it (see LargeIntegersKernels.h).  Otherwise
	   each step drops a nonzero low digit, and the answer depends on the steps: those
	   over 64-bit limbs are not the loop's (those over 32-bit limbs are, carries
	   included), so the loop runs.  It also runs for small moduli (liMontLoopDigits is at
	   least 1, so thirdLen = 0 is one), on shapes the plugin never passes, and when the
	   scratch memory cannot be allocated.  Its one call is this one, which the compilers
	   inline: on a small modulus the primitive's call is the only one, as when the loop
	   was in the primitive. */
	if (thirdLen >= liMontLoopDigits
		&& firstLen <= thirdLen && secondLen <= thirdLen && (firstLen == 0 || secondLen >= 1)
		&& (unsigned int) (DIGIT(pThird[0]) * mInv) == 0xFFFFFFFFU
		&& liMontDigits(pFirst, firstLen, pSecond, secondLen, pThird, thirdLen, mInv, pRes)) {
		return;
	}
	liDigitMontgomery32(pFirst, firstLen, pSecond, secondLen, pThird, thirdLen, mInv, pRes);
}


/*** Greatest common divisor ***/

/* Lehmer's algorithm as Knuth gives it (The Art of Computer Programming 2, 4.5.2,
   Algorithm L), the algorithm of Integer>>gcd:.  While v >= 2^64: uHat and vHat are the
   LI_GCD_HAT_BITS top bits of u and the bits of v at the same place; Euclid's steps run
   on them, with the cofactors A, B, C, D, as long as both ends of the range of each
   quotient agree, so that each quotient is that of the full numbers; then one pass over
   the limbs replaces u, v by A u + B v, C u + D v.  When no step agreed (B = 0: a large
   quotient), one division replaces u, v by v, u mod v.  Below 2^64 the remainders are
   machine words: Euclid's algorithm on unsigned 64-bit values.
   The cofactors are kept below 2^32, one limb of either size: a step that would make one
   larger stops the run of steps (any prefix of the run is exact).  With 62-bit hats
   Knuth's test ends every run before that: the cofactor of a negative sign stays below
   vHat (vHat + C > 0, vHat + D > 0), and vHat times the next cofactor is at most the
   first uHat, below 2^62; so each run gains about 31 bits and the bound is a guard. */

#define LI_GCD_HAT_BITS 62
/* The largest cofactor (at most 2^32 - 1, so that it fits a 32-bit limb) */
#if !defined(LI_GCD_COFACTOR_MAX)
# define LI_GCD_COFACTOR_MAX 0xFFFFFFFFULL
#endif
/* Quotients below this are found by subtraction in the steps on the hats (at least 1) */
#if !defined(LI_GCD_SMALL_QUOTIENT)
# define LI_GCD_SMALL_QUOTIENT 8
#endif
#if defined(LI_TUNABLE)
unsigned long long liGcdCofactorMax = LI_GCD_COFACTOR_MAX;
long long liGcdSmallQuotient = LI_GCD_SMALL_QUOTIENT;
#else
# define liGcdCofactorMax LI_GCD_COFACTOR_MAX
# define liGcdSmallQuotient LI_GCD_SMALL_QUOTIENT
#endif

/* The number of significant limbs of x[0 .. n) */
static sqInt
liTrim(const liLimb *x, sqInt n)
{
	while (n > 0 && x[n - 1] == 0) {
		n -= 1;
	}
	return n;
}

/* The position of the top bit of the limb x != 0, plus one */
static sqInt
liLimbBits(liLimb x)
{
	sqInt n = 0;

#if LI_LIMB_BITS == 64
	if (x >> 32) { n += 32; x >>= 32; }
#endif
	if (x >> 16) { n += 16; x >>= 16; }
	if (x >> 8) { n += 8; x >>= 8; }
	if (x >> 4) { n += 4; x >>= 4; }
	if (x >> 2) { n += 2; x >>= 2; }
	if (x >> 1) { n += 1; x >>= 1; }
	return n + (sqInt) x;
}

/* The bits lo .. lo + LI_GCD_HAT_BITS - 1 of x[0 .. n) (zeros past its end), lo >= 0 */
static unsigned long long
liGcdHat(const liLimb *x, sqInt n, sqInt lo)
{
	sqInt i = lo / LI_LB, off = lo % LI_LB, got;
	unsigned long long r;

	if (i >= n) {
		return 0;
	}
	r = (unsigned long long) (x[i] >> off);
	got = LI_LB - off;
	for (i += 1; got < 64 && i < n; i += 1) {
		r |= (unsigned long long) x[i] << got;
		got += LI_LB;
	}
	return r & ((1ULL << LI_GCD_HAT_BITS) - 1);
}

/* t[0 .. n) := a x - b y and w[0 .. n) := d y - c x, both known to be at least 0 and
   below B^n; x, y have n limbs; a, b, c, d < 2^32.  Two carry chains each, as liMul1
   then liSubMul1 would run them. */
static void
liGcdMatrix(liLimb *t, liLimb *w, const liLimb *x, const liLimb *y, sqInt n,
		liLimb a, liLimb b, liLimb c, liLimb d)
{
	liLimb ca = 0, cb = 0, cc = 0, cd = 0, pl, ml;
	liDLimb p, m;
	sqInt i;

	for (i = 0; i < n; i += 1) {
		p = (liDLimb) x[i] * a + ca;
		m = (liDLimb) y[i] * b + cb;
		pl = (liLimb) p;
		ml = (liLimb) m;
		ca = (liLimb) (p >> LI_LB);
		cb = (liLimb) (m >> LI_LB) + (pl < ml);
		t[i] = pl - ml;
		p = (liDLimb) y[i] * d + cd;
		m = (liDLimb) x[i] * c + cc;
		pl = (liLimb) p;
		ml = (liLimb) m;
		cd = (liLimb) (p >> LI_LB);
		cc = (liLimb) (m >> LI_LB) + (pl < ml);
		w[i] = pl - ml;
	}
}

#if defined(LI_TUNABLE)
/* For the tests: the division steps of the gcd that went through Burnikel & Ziegler, the
   first steps that were divisions from the digits, those that left no remainder, and the
   binary steps of liGcd64 */
long liGcdBZSteps, liGcdFirstDivisions, liGcdFirstExact, liGcd64Steps;
# define LI_GCD_COUNT(counter) ((counter) += 1)
#else
# define LI_GCD_COUNT(counter) ((void) 0)
#endif

/* q, us := the quotient and the remainder of us (un limbs) by vs (vn < un limbs, its top
   bit set), with the top vn limbs of us below vs (liDivRem's contract): Burnikel &
   Ziegler's division where liDigitDiv would take it (liUseBZ), with its scratch on the C
   stack or malloc'ed, else (and when that malloc fails) algorithm D.  A zero top limb of
   us is left out when the limb below it is below the top limb of vs, so that the vn
   limbs below it are below vs: a quotient limb fewer (one row of algorithm D instead of
   two for a quotient below the base).  Only that limb: comparing all vn limbs, when they
   were those of vs (us = vs B, a quotient of exactly the base), cost a pass. */
static void
liGcdDivide(liLimb *q, liLimb *us, sqInt un, const liLimb *vs, sqInt vn)
{
	liLimb stackLimbs[LI_STACK_LIMBS], *scratch = 0;

	if (us[un - 1] == 0 && un - 1 > vn && us[un - 2] < vs[vn - 1]) {
		un -= 1;
	}
	if (liUseBZ(un, vn)) {
		scratch = liScratch(liDivRemBZScratch(un - vn, vn), stackLimbs);
	}
	if (scratch != 0) {
		LI_GCD_COUNT(liGcdBZSteps);
		liDivRemBZ(q, us, un, vs, vn, scratch);
		if (scratch != stackLimbs) {
			LI_FREE(scratch);
		}
	}
	else {
		liDivRem(q, us, un, vs, vn);
	}
}

/* u[0 .. vn) := us[0 .. vn) shifted right by s (0 <= s < LI_LB) */
static void
liGcdUnshift(liLimb *u, const liLimb *us, sqInt vn, sqInt s)
{
	sqInt i;

	if (s == 0) {
		memcpy(u, us, vn * sizeof(liLimb));
		return;
	}
	for (i = 0; i < vn - 1; i += 1) {
		u[i] = (us[i] >> s) | (us[i + 1] << (LI_LB - s));
	}
	u[vn - 1] = us[vn - 1] >> s;
}

/* u[0 .. un) := u mod v; v has vn >= 1 limbs, its top one nonzero, vn <= un.  Answer the
   remainder's significant limbs.  us (un + 1 limbs), vs (vn) and q (un + 1 - vn) are
   scratch: the operands shifted until the top bit of v is set, for the division. */
static sqInt
liGcdMod(liLimb *u, sqInt un, const liLimb *v, sqInt vn, liLimb *us, liLimb *vs, liLimb *q)
{
	sqInt s = LI_LB - liLimbBits(v[vn - 1]), i;

	if (s == 0) {
		memcpy(vs, v, vn * sizeof(liLimb));
		memcpy(us, u, un * sizeof(liLimb));
		us[un] = 0;
	}
	else {
		for (i = vn - 1; i > 0; i -= 1) {
			vs[i] = (v[i] << s) | (v[i - 1] >> (LI_LB - s));
		}
		vs[0] = v[0] << s;
		us[un] = u[un - 1] >> (LI_LB - s);
		for (i = un - 1; i > 0; i -= 1) {
			us[i] = (u[i] << s) | (u[i - 1] >> (LI_LB - s));
		}
		us[0] = u[0] << s;
	}
	/* us[un] < 2^s <= vs[vn - 1]: the top vn limbs of us are below vs */
	liGcdDivide(q, us, un + 1, vs, vn);
	liGcdUnshift(u, us, vn, s);
	return liTrim(u, vn);
}

/* Limb i of the n digits at x (zeros past their end) */
static liLimb
liDigitsLimb(const unsigned int *x, sqInt n, sqInt i)
{
#if LI_LIMB_BITS == 64
	liLimb lo = 2 * i < n ? (liLimb) DIGIT(x[2 * i]) : 0;
	liLimb hi = 2 * i + 1 < n ? (liLimb) DIGIT(x[2 * i + 1]) : 0;

	return lo | (hi << 32);
#else
	return i < n ? (liLimb) DIGIT(x[i]) : 0;
#endif
}

/* dst[0 .. limbs) := the n digits at x shifted left by s (0 <= s < LI_LB), as limbs
   (limbs >= liLimbsFor(n)); one pass, the limbs below the last full one read without
   bounds checks */
static void
liLoadShifted(liLimb *dst, const unsigned int *x, sqInt n, sqInt limbs, sqInt s)
{
	sqInt i, full = n / LI_DIGITS_PER_LIMB;

	if (s == 0) {
		liLoad(dst, x, n, 0);
		for (i = liLimbsFor(n); i < limbs; i += 1) {
			dst[i] = 0;
		}
		return;
	}
#if LI_LIMB_BITS == 64
# define LI_FULL_LIMB(k) ((liLimb) DIGIT(x[2 * (k)]) | ((liLimb) DIGIT(x[2 * (k) + 1]) << 32))
#else
# define LI_FULL_LIMB(k) ((liLimb) DIGIT(x[k]))
#endif
	if (full > 0) {
		dst[0] = LI_FULL_LIMB(0) << s;
	}
	for (i = 1; i < full; i += 1) {
		dst[i] = (LI_FULL_LIMB(i) << s) | (LI_FULL_LIMB(i - 1) >> (LI_LB - s));
	}
#undef LI_FULL_LIMB
	for (i = full; i < limbs; i += 1) {
		dst[i] = (liDigitsLimb(x, n, i) << s) | (i > 0 ? liDigitsLimb(x, n, i - 1) >> (LI_LB - s) : 0);
	}
}

/* The bits lo .. lo + LI_GCD_HAT_BITS - 1 of the n digits at x (zeros past their end), lo >= 0:
   liGcdHat of their limbs */
static unsigned long long
liGcdHatDigits(const unsigned int *x, sqInt n, sqInt lo)
{
	sqInt i = lo / 32, off = lo % 32, got;
	unsigned long long r;

	if (i >= n) {
		return 0;
	}
	r = (unsigned long long) (DIGIT(x[i]) >> off);
	got = 32 - off;
	for (i += 1; got < 64 && i < n; i += 1) {
		r |= (unsigned long long) DIGIT(x[i]) << got;
		got += 32;
	}
	return r & ((1ULL << LI_GCD_HAT_BITS) - 1);
}

/* The number of trailing zero bits of x != 0 */
static int
liCtz64(unsigned long long x)
{
#if defined(__GNUC__)
	return __builtin_ctzll(x);
#else
	int n = 0;

	while ((x & 1) == 0) {
		x >>= 1;
		n += 1;
	}
	return n;
#endif
}

/* Quotients from 2^LI_GCD64_DIVIDE_BITS on, of the odd parts of the operands of liGcd64,
   take a division */
#if !defined(LI_GCD64_DIVIDE_BITS)
# define LI_GCD64_DIVIDE_BITS 8
#endif

/* gcd(a, b) of machine words: Stein's binary algorithm, whose steps take off a bit or more
   each, after one division of the larger odd part by the smaller one when the quotient is
   at least 2^LI_GCD64_DIVIDE_BITS: (2^63 - 1, 2^31), whose odd parts are 2^63 - 1 and 1,
   took 63 binary steps, and takes that division only (clang -O2, x86_64: 72 -> 10 ns;
   random 63-bit operands 96 -> 99 ns).  Only there: tested in every step, the division
   cost 20% on random operands of equal sizes. */
static unsigned long long
liGcd64(unsigned long long a, unsigned long long b)
{
	unsigned long long t;
	int s;

	if (a == 0 || b == 0) {
		return a | b;
	}
	s = liCtz64(a | b);
	a >>= liCtz64(a);
	b >>= liCtz64(b);
	if (a > b) {
		t = a; a = b; b = t;
	}
	if ((b >> LI_GCD64_DIVIDE_BITS) >= a) {
		/* b mod a has the gcd of the odd a and b: Stein's steps go on from it */
		b %= a;
		if (b == 0) {
			return a << s;
		}
	}
	do {
		LI_GCD_COUNT(liGcd64Steps);
		b >>= liCtz64(b);
		if (a > b) {
			t = a; a = b; b = t;
		}
		b -= a;
	} while (b != 0);
	return a << s;
}

/* The value of x[0 .. n), n limbs holding at most 64 bits */
static unsigned long long
liValue64(const liLimb *x, sqInt n)
{
	unsigned long long r = 0;
	sqInt i;

	for (i = n - 1; i >= 0; i -= 1) {
		r = LI_LB == 64 ? (unsigned long long) x[i] : (r << (LI_LB % 64)) | (unsigned long long) x[i];
	}
	return r;
}

/* Euclid's steps on the hats uh >= vh (Knuth's test, small quotients by subtraction, the
   cofactors below liGcdCofactorMax): store the cofactors A, B, C, D at m[0 .. 4).  B = 0
   when no step agreed: then the step on the full numbers is a division. */
static LI_ALWAYS_INLINE void
liGcdHatSteps(long long uh, long long vh, long long *m)
{
	long long A, B, C, D, T, qq, ua, ub2, vc, vd, r1, r2, k;
	unsigned long long mc, md;

	A = 1; B = 0; C = 0; D = 1;
	for (;;) {
		vc = vh + C;
		vd = vh + D;
		ua = uh + A;
		ub2 = uh + B;
		if (vc <= 0 || vd <= 0 || ua < 0 || ub2 < 0) {
			break;
		}
		/* qq := ua // vc, by subtraction when it is small (most quotients are 1, 2 or
		   3, and a 64-bit division costs tens of cycles), then the test that
		   ub2 // vd = qq */
		r1 = ua - vc;
		for (qq = 1; qq < liGcdSmallQuotient && r1 >= vc; qq += 1) {
			r1 -= vc;
		}
		if (r1 < 0) {
			/* ua < vc: a zero quotient, which full numbers u >= v never have */
			break;
		}
		if (r1 >= vc) {
			qq = ua / vc;
			if (qq != ub2 / vd || (unsigned long long) qq > liGcdCofactorMax) {
				break;
			}
		}
		else {
			r2 = ub2;
			for (k = 0; k < qq && r2 >= vd; k += 1) {
				r2 -= vd;
			}
			if (k < qq || r2 >= vd) {
				break;
			}
		}
		/* the signs of A, C (and of B, D) differ, or one is 0 */
		mc = (unsigned long long) (A < 0 ? -A : A) + (unsigned long long) qq * (unsigned long long) (C < 0 ? -C : C);
		md = (unsigned long long) (B < 0 ? -B : B) + (unsigned long long) qq * (unsigned long long) (D < 0 ? -D : D);
		if (mc > liGcdCofactorMax || md > liGcdCofactorMax) {
			break;
		}
		T = A - qq * C; A = C; C = T;
		T = B - qq * D; B = D; D = T;
		T = uh - qq * vh; uh = vh; vh = T;
	}
	m[0] = A; m[1] = B; m[2] = C; m[3] = D;
}

/* The scratch limbs of liGcdLimbs for operands of at most n limbs */
static sqInt
liGcdScratch(sqInt n)
{
	return 7 * (n + 1);
}

/* gcd of u[0 .. un) and v[0 .. vn), un >= vn, u >= v > 0 as numbers, both copied into
   scratch (liGcdScratch(un) limbs, the copies included).  Leaves the gcd in g's first
   limbs and answers how many it has.  first, when not 0, holds the cofactors of the
   steps on the hats of these u and v (liGcdHatSteps), already computed.  Out of line: in
   liDigitGcd its loop ran 6% slower (x86_64, clang 18, 20,000-bit operands). */
static LI_NOINLINE sqInt
liGcdLimbs(liLimb **pg, liLimb *scratch, sqInt n, const long long *first)
{
	liLimb *u = scratch, *v = u + (n + 1), *t = v + (n + 1), *w = t + (n + 1);
	liLimb *us = w + (n + 1), *vs = us + (n + 1), *q = vs + (n + 1), *x;
	sqInt un = liTrim(u, n), vn = liTrim(v, n), ub, lo, k;
	long long A, B, C, D, uh, vh, m[4];
	unsigned long long r;

	while (vn > 64 / LI_LB) {
		/* u >= v >= 2^64 */
		if (first == 0) {
			ub = (un - 1) * LI_LB + liLimbBits(u[un - 1]);
			lo = ub - LI_GCD_HAT_BITS;
			uh = (long long) liGcdHat(u, un, lo);
			vh = (long long) liGcdHat(v, vn, lo);
			liGcdHatSteps(uh, vh, m);
			first = m;
		}
		A = first[0]; B = first[1]; C = first[2]; D = first[3];
		first = 0;
		if (B == 0) {
			/* u, v := v, u mod v */
			un = liGcdMod(u, un, v, vn, us, vs, q);
			x = u; u = v; v = x;
			k = un; un = vn; vn = k;
			continue;
		}
		for (k = vn; k < un; k += 1) {
			v[k] = 0;
		}
		if (B < 0) {
			/* A > 0, B < 0, C <= 0, D > 0 (B != 0 here) */
			liGcdMatrix(t, w, u, v, un, (liLimb) A, (liLimb) -B, (liLimb) -C, (liLimb) D);
		}
		else {
			/* A <= 0, B > 0, C > 0, D < 0: t := B v - |A| u, w := C u - |D| v */
			liGcdMatrix(t, w, v, u, un, (liLimb) B, (liLimb) -A, (liLimb) -D, (liLimb) C);
		}
		x = u; u = t; t = x;
		x = v; v = w; w = x;
		k = un;
		un = liTrim(u, k);
		vn = liTrim(v, k);
	}
	if (vn == 0) {
		*pg = u;
		return un;
	}
	/* v < 2^64; gcd(u, 1) = 1 needs no division of u */
	r = liValue64(v, vn);
	if (r == 1) {
		u[0] = 1;
		*pg = u;
		return 1;
	}
	if (un > 64 / LI_LB) {
		un = liGcdMod(u, un, v, vn, us, vs, q);
	}
	r = liGcd64(r, liValue64(u, un));
	u[0] = (liLimb) r;
	if (LI_LB < 64) {
		u[1] = (liLimb) (r >> (LI_LB % 64));
	}
	*pg = u;
	return liTrim(u, 64 / LI_LB);
}

unsigned long long
liGcdSmall(sqInt a, sqInt b)
{
	/* the magnitudes in unsigned arithmetic, which also holds that of SmallInteger minVal */
	return liGcd64(a < 0 ? 0ULL - (unsigned long long) a : (unsigned long long) a,
		       b < 0 ? 0ULL - (unsigned long long) b : (unsigned long long) b);
}

sqInt
liDigitGcd(unsigned int *pFirst, sqInt firstLen, unsigned int *pSecond, sqInt secondLen,
		unsigned int *pRes, sqInt resLen)
{
	liLimb stackLimbs[LI_STACK_LIMBS];
	liLimb *limbs, *g, *us, *vs;
	unsigned int *pA, *pB;
	sqInt fn, sn, n, gn, i, cmp, an, bn, un, vn, s, lo;
	long long m[4];

	while (firstLen > 0 && DIGIT(pFirst[firstLen - 1]) == 0) {
		firstLen -= 1;
	}
	while (secondLen > 0 && DIGIT(pSecond[secondLen - 1]) == 0) {
		secondLen -= 1;
	}
	/* gcd(x, 0) = x; gcd(0, 0) = 0, the second */
	if (secondLen == 0 && firstLen != 0) {
		return LI_GCD_FIRST;
	}
	if (firstLen == 0) {
		return LI_GCD_SECOND;
	}
	cmp = firstLen - secondLen;
	for (i = firstLen - 1; cmp == 0 && i >= 0; i -= 1) {
		cmp = DIGIT(pFirst[i]) == DIGIT(pSecond[i]) ? 0 : DIGIT(pFirst[i]) > DIGIT(pSecond[i]) ? 1 : -1;
	}
	/* gcd(x, x) = x, the second (Integer>>gcd: answers the argument's magnitude) */
	if (cmp == 0) {
		return LI_GCD_SECOND;
	}
	fn = liLimbsFor(firstLen);
	sn = liLimbsFor(secondLen);
	n = fn > sn ? fn : sn;
	limbs = liScratch(liGcdScratch(n), stackLimbs);
	if (limbs == 0) {
		return -1;
	}
	/* A, the larger operand, into u, B into v, both zero up to n limbs */
	if (cmp > 0) {
		pA = pFirst; an = firstLen; pB = pSecond; bn = secondLen;
	}
	else {
		pA = pSecond; an = secondLen; pB = pFirst; bn = firstLen;
	}
	un = liLimbsFor(an);
	vn = liLimbsFor(bn);
	/* When the first step is a division (B >= 2^64 and no step on the hats agreed, as for
	   a multiple of B), it starts from the digits: A and B shifted into the division's
	   scratch (us, vs) at once; a zero remainder makes B the gcd, answered as an operand */
	m[0] = 1; m[1] = 1;
	if (bn > 2) {
		lo = (an - 1) * 32 + liLimbBits(DIGIT(pA[an - 1])) - LI_GCD_HAT_BITS;
		liGcdHatSteps((long long) liGcdHatDigits(pA, an, lo), (long long) liGcdHatDigits(pB, bn, lo), m);
	}
	if (m[1] == 0) {
		us = limbs + 4 * (n + 1);
		vs = us + (n + 1);
		s = LI_LB - liLimbBits(liDigitsLimb(pB, bn, vn - 1));
		liLoadShifted(vs, pB, bn, vn, s);
		liLoadShifted(us, pA, an, un + 1, s);
		liGcdDivide(vs + (n + 1), us, un + 1, vs, vn);
		LI_GCD_COUNT(liGcdFirstDivisions);
		if (liTrim(us, vn) == 0) {
			LI_GCD_COUNT(liGcdFirstExact);
			if (limbs != stackLimbs) {
				LI_FREE(limbs);
			}
			return pB == pFirst ? LI_GCD_FIRST : LI_GCD_SECOND;
		}
		/* u, v := B, A mod B */
		liLoad(limbs, pB, bn, 0);
		liGcdUnshift(limbs + (n + 1), us, vn, s);
		un = vn;
	}
	else {
		liLoad(limbs, pA, an, 0);
		liLoad(limbs + (n + 1), pB, bn, 0);
	}
	for (i = un; i <= n; i += 1) {
		limbs[i] = 0;
	}
	for (i = vn; i <= n; i += 1) {
		limbs[(n + 1) + i] = 0;
	}
	gn = liGcdLimbs(&g, limbs, n, m[1] == 0 || bn <= 2 ? 0 : m);
	liStore(pRes, resLen, g, gn, 0);
	if (limbs != stackLimbs) {
		LI_FREE(limbs);
	}
	gn *= LI_DIGITS_PER_LIMB;
	if (gn > resLen) {
		gn = resLen;
	}
	while (gn > 0 && DIGIT(pRes[gn - 1]) == 0) {
		gn -= 1;
	}
	return gn;
}
