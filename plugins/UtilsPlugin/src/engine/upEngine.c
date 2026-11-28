/* upEngine.c -- the engine of the UtilsPlugin (upEngine.h): fused
 * multiply-add, the splitting of bytes, the de Casteljau scheme, Knuth's
 * generator and Vigna's SplitMix64, the printing of integers and floats, and
 * the reading of decimal numbers.  No VM header: the glue
 * (src/common/UtilsPlugin.c) and the C tests (tests/enginetest.c) call it.
 * Compile it with src/ on the include path, for Ryu's headers (src/ryu).
 *
 * Compile with -ffp-contract=off: every rounding of up_bezier is the one
 * written here, so that the Smalltalk twin (UtilsPluginSmalltalk, with an
 * exact fma) answers the same bits.
 */

#include <float.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>		/* before rng-double.c, which includes it: outside its hidden visibility */
#include <string.h>

#include "upEngine.h"


/*** Fused multiply-add ***/

double
up_fma(double x, double y, double z)
{
	return fma(x, y, z);
}


/*** Splitting bytes ***/

void
up_byte_set(unsigned char set[256], const unsigned char *delimiters, size_t count)
{
	size_t i;

	memset(set, 0, 256);
	for (i = 0; i < count; i++) {
		set[delimiters[i]] = 1;
	}
}

void
up_split_init(up_splitter *it, const unsigned char *s, size_t n, const unsigned char set[256], int inclusive)
{
	it->s = s;
	it->set = set;
	it->n = n;
	it->pos = 0;
	it->inclusive = inclusive != 0;
	it->done = 0;
}

int
up_split_next(up_splitter *it, size_t *start, size_t *length)
{
	size_t end;

	if (it->done) {
		return 0;
	}
	if (!it->inclusive) {
		while (it->pos < it->n && it->set[it->s[it->pos]]) {
			it->pos++;
		}
		if (it->pos == it->n) {
			it->done = 1;
			return 0;
		}
	}
	end = it->pos;
	while (end < it->n && !it->set[it->s[end]]) {
		end++;
	}
	*start = it->pos;
	*length = end - it->pos;
	if (end == it->n) {
		/* the last field: dropped when empty (inclusive), never empty
		 * otherwise */
		it->done = 1;
		return *length > 0;
	}
	it->pos = end + 1;
	return 1;
}


/*** Bezier curves ***/

void
up_bezier(const double *xs, const double *ys, size_t n, double t, double *qx, double *qy)
{
	double h = 1.0, u = 1.0 - t, h1, x, y, px = xs[0], py = ys[0];
	size_t k;

	for (k = 1; k < n; k++) {
		h *= fma(t, (double)n, (-t) * (double)k);
		h /= fma(u, (double)k, h);
		x = xs[k] * h;
		y = ys[k] * h;
		h1 = 1.0 - h;
		px = fma(px, h1, x);
		py = fma(py, h1, y);
	}
	*qx = px;
	*qy = py;
}


/*** Knuth's generator ***/

/* rng-double.c, by D. E. Knuth, in the public domain "AS LONG AS YOU MAKE
 * ABSOLUTELY NO CHANGES": it is included as it is (src/knuth, the file of
 * https://www-cs-faculty.stanford.edu/~knuth/programs/rng-double.c, SHA256
 * e8bc0a86...8c46fed), and only renamed from outside, so that its globals
 * and its test program cannot clash with other names of the VM.  Its state
 * ran_u is a global, so each generator of the image keeps its own state in
 * a ByteArray, copied into ran_u before Knuth's functions run and out of it
 * after: the VM runs primitives on one thread. */
#define ran_u up_knuth_ran_u
#define ranf_array up_knuth_ranf_array
#define ranf_arr_buf up_knuth_ranf_arr_buf
#define ranf_arr_dummy up_knuth_ranf_arr_dummy
#define ranf_arr_started up_knuth_ranf_arr_started
#define ranf_arr_ptr up_knuth_ranf_arr_ptr
#define ranf_start up_knuth_ranf_start
#define ranf_arr_cycle up_knuth_ranf_arr_cycle
#define main up_knuth_rng_double_main
#if defined(__GNUC__) || defined(__clang__)
# pragma GCC visibility push(hidden)
#endif
#include "../knuth/rng-double.c"
#if defined(__GNUC__) || defined(__clang__)
# pragma GCC visibility pop
#endif
#undef main

_Static_assert(KK == UP_KNUTH_KK, "upEngine.h: Knuth's long lag");
_Static_assert(QUALITY == UP_KNUTH_QUALITY, "upEngine.h: Knuth's quality");
_Static_assert(sizeof(double) == 8, "upEngine.h: the states are arrays of 8-byte doubles");

void
up_knuth_start(int64_t seed, double state[UP_KNUTH_KK])
{
	ranf_start((long)seed);
	memcpy(state, ran_u, sizeof ran_u);
}

void
up_knuth_cycle(double state[UP_KNUTH_KK], double buffer[UP_KNUTH_QUALITY])
{
	memcpy(ran_u, state, sizeof ran_u);
	ranf_array(buffer, QUALITY);
	buffer[KK] = -1;
	memcpy(state, ran_u, sizeof ran_u);
}

double
up_knuth_selftest(void)
{
	static double a[2009];
	double saved[KK], result;
	int m;

	memcpy(saved, ran_u, sizeof ran_u);
	ranf_start(310952);
	for (m = 0; m < 2009; m++) {
		ranf_array(a, 1009);
	}
	result = ran_u[0];
	memcpy(ran_u, saved, sizeof ran_u);
	return result;
}


/*** Vigna's SplitMix64 ***/

/* splitmix64.c, by Sebastiano Vigna (2015), dedicated to the public domain:
 * it is included as it is (src/vigna, SHA256 675db831...8f23a45b), and only
 * renamed from outside, like Knuth's file: its state, the static x, and its
 * next() (whose declaration has no prototype; it takes no argument).  Each
 * generator of the image keeps its own state, a DoubleWordArray of 1 (the
 * state of Pharo's Random), copied into x before next() runs and out of it
 * after.  Last in this file: x and next are #undef'd after it. */
#define x up_splitmix64_x
#define next up_splitmix64_next_raw
#if defined(__GNUC__) || defined(__clang__)
# pragma GCC visibility push(hidden)
#endif
#include "../vigna/splitmix64.c"
#if defined(__GNUC__) || defined(__clang__)
# pragma GCC visibility pop
#endif

uint64_t
up_splitmix64_next(uint64_t *state)
{
	uint64_t z;

	x = *state;
	z = next();
	*state = x;
	return z;
}

void
up_splitmix64_fill(uint64_t *state, uint64_t *out, size_t n)
{
	size_t i;

	x = *state;
	for (i = 0; i < n; i++) {
		out[i] = next();
	}
	*state = x;
}

#undef x
#undef next

double
up_splitmix64_fraction(uint64_t output)
{
	return (double)(output >> 11) / 9007199254740992.0;	/* 2^53 */
}


/*** Integers to digits ***/

static const char up_digits[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

/* The digits of m in base, the last one at end[-1]; answers their number.
 * Bases 10 and 16 and the other powers of two have their own loops, which
 * divide by constants or shift: a 64-bit division by a variable is slow,
 * WebAssembly's i64.div_u most of all */
static size_t
up_digits_of(uint64_t m, unsigned base, char *end)
{
	char *p = end;

	switch (base) {
	case 10:
		do { *--p = (char)('0' + m % 10); m /= 10; } while (m);
		break;
	case 16:
		do { *--p = up_digits[m & 15]; m >>= 4; } while (m);
		break;
	case 2: case 4: case 8: case 32: {
		unsigned shift = base == 2 ? 1 : base == 4 ? 2 : base == 8 ? 3 : 5;
		do { *--p = up_digits[m & (base - 1)]; m >>= shift; } while (m);
		break;
	}
	default:
		do { *--p = up_digits[m % base]; m /= base; } while (m);
	}
	return (size_t)(end - p);
}

static size_t
up_count_digits(uint64_t m, unsigned base)
{
	size_t n = 1;

	while (m >= base) {
		m /= base;
		n++;
	}
	return n;
}

size_t
up_print_integer_size(int64_t value, unsigned base, size_t length, int mode)
{
	uint64_t m;
	size_t digits, total;

	if (base < 2 || base > 36) {
		return 0;
	}
	m = value < 0 ? 0 - (uint64_t)value : (uint64_t)value;
	digits = up_count_digits(m, base);
	switch (mode) {
	case UP_PRINT_SPACES:
	case UP_PRINT_ZEROS:
		total = digits + (value < 0);
		return total < length ? length : total;
	case UP_PRINT_EXACT:
		return value < 0 || digits > length ? 0 : length;
	default:
		return 0;
	}
}

size_t
up_print_integer(int64_t value, unsigned base, size_t length, int mode, char *out)
{
	char buffer[64];
	uint64_t m;
	size_t size, digits, total, i = 0;

	if (!(size = up_print_integer_size(value, base, length, mode))) {
		return 0;
	}
	m = value < 0 ? 0 - (uint64_t)value : (uint64_t)value;
	digits = up_digits_of(m, base, buffer + sizeof buffer);
	total = digits + (value < 0);
	if (mode == UP_PRINT_SPACES) {
		for (; total + i < size; i++) {
			out[i] = ' ';
		}
	}
	if (value < 0) {
		out[i++] = '-';
	}
	for (; i + digits < size; i++) {
		out[i] = '0';
	}
	memcpy(out + i, buffer + sizeof buffer - digits, digits);
	return size;
}


/*** Floats to digits ***/

/* Ryu's tables and 128-bit arithmetic (src/ryu, unchanged: Apache-2.0 or
 * Boost, src/ryu/LICENSE-Apache2 and LICENSE-Boost), and its d2d adapted to
 * the digits that Pharo chooses (upRyu.c, under the same licences) */
#include "ryu/common.h"
#include "ryu/d2s_intrinsics.h"
#include "ryu/d2s_full_table.h"
#include "upRyu.c"

static int
up_decimal_length(uint64_t v)
{
	int n = 1;

	while (v >= 10) {
		v /= 10;
		n++;
	}
	return n;
}

int
up_float_digits(double v, uint64_t *digits, int *exponent)
{
	uint64_t raw, ieeeMantissa, q;
	uint32_t ieeeExponent;
	floating_decimal_64 fd;
	int n;

	memcpy(&raw, &v, sizeof raw);
	ieeeMantissa = raw & ((1ULL << DOUBLE_MANTISSA_BITS) - 1);
	ieeeExponent = (uint32_t)((raw >> DOUBLE_MANTISSA_BITS) & ((1u << DOUBLE_EXPONENT_BITS) - 1));
	if ((raw >> 63) || ieeeExponent == (1u << DOUBLE_EXPONENT_BITS) - 1 || (ieeeExponent == 0 && ieeeMantissa == 0)) {
		return 0;	/* negative, -0.0, an infinity, a NaN, or +0.0 */
	}
	if (up_ryu_d2d_small_int(ieeeMantissa, ieeeExponent, &fd)) {
		/* an integer below 2^53: its trailing zeros go to the exponent, as
		 * d2s_buffered_n does */
		while ((q = div10(fd.mantissa)) * 10 == fd.mantissa) {
			fd.mantissa = q;
			fd.exponent++;
		}
	} else {
		fd = up_ryu_d2d(ieeeMantissa, ieeeExponent);
	}
	n = up_decimal_length(fd.mantissa);
	*digits = fd.mantissa;
	*exponent = fd.exponent + n;
	return n;
}

/* The layout of Float>>absPrintExactlyOn:base: for the digits d[0 .. n-1]
 * of 0.d * 10^k: fixed notation for k in -3 .. 6 ('0.000123', '0.5',
 * '123.0', '123.45', '1000000.0'), else one digit, the point, the others (or
 * '0') and the exponent k - 1 ('1.0e7', '1.2345e-5') */
static size_t
up_float_layout(const char *d, int n, int k, char *out)
{
	size_t len = 0;
	int i;

	if (n < 1 || n > 17) {
		return 0;	/* never: up_float_digits answers 1 .. 17 digits */
	}
	if (k >= -3 && k <= 6) {
		if (k <= 0) {
			out[len++] = '0';
			out[len++] = '.';
			for (i = 0; i < -k; i++) {
				out[len++] = '0';
			}
			memcpy(out + len, d, (size_t)n);
			len += (size_t)n;
		} else if (n > k) {
			memcpy(out + len, d, (size_t)k);
			len += (size_t)k;
			out[len++] = '.';
			memcpy(out + len, d + k, (size_t)(n - k));
			len += (size_t)(n - k);
		} else {
			memcpy(out + len, d, (size_t)n);
			len += (size_t)n;
			for (i = n; i < k; i++) {
				out[len++] = '0';
			}
			out[len++] = '.';
			out[len++] = '0';
		}
		return len;
	}
	out[len++] = d[0];
	out[len++] = '.';
	if (n > 1) {
		memcpy(out + len, d + 1, (size_t)(n - 1));
		len += (size_t)(n - 1);
	} else {
		out[len++] = '0';
	}
	out[len++] = 'e';
	len += up_print_integer((int64_t)k - 1, 10, 0, UP_PRINT_SPACES, out + len);
	return len;
}

size_t
up_print_float(double v, int mode, char *out)
{
	char d[20] = { 0 };
	uint64_t raw, digits;
	size_t len = 0;
	int n, k, i;

	memcpy(&raw, &v, sizeof raw);
	if (mode == UP_PRINT_SIGNED) {
		if (((raw >> DOUBLE_MANTISSA_BITS) & 0x7FF) == 0x7FF) {
			return 0;
		}
		if (raw >> 63) {
			out[len++] = '-';
		}
		if ((raw << 1) == 0) {
			memcpy(out + len, "0.0", 3);
			return len + 3;
		}
		raw &= ~(1ULL << 63);
		memcpy(&v, &raw, sizeof v);
	} else if (mode != UP_PRINT_ABS) {
		return 0;
	}
	if (!(n = up_float_digits(v, &digits, &k))) {
		return 0;
	}
	for (i = n; i > 0; i--) {
		d[i - 1] = (char)('0' + digits % 10);
		digits /= 10;
	}
	return len + up_float_layout(d, n, k, out + len);
}


/*** Decimal numbers to Integers and Floats ***/

/* t and e for 10^q, q in UP_POW10_MIN .. UP_POW10_MAX: t * 2^e <= 10^q <
 * (t + 1) * 2^e (tools/pow10table.py) */
#include "upPow10.h"

/* The doubles 10^0 .. 10^22: exact */
static const double up_exact_pow10[23] = {
	1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
	1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
};

static void
up_mul64(uint64_t a, uint64_t b, uint64_t *hi, uint64_t *lo)
{
#if defined(__SIZEOF_INT128__)
	unsigned __int128 p = (unsigned __int128)a * b;

	*hi = (uint64_t)(p >> 64);
	*lo = (uint64_t)p;
#else
	*lo = umul128(a, b, hi);	/* Ryu's portable product */
#endif
}

static int
up_leading_zeros(uint64_t x)	/* x != 0 */
{
#if defined(__GNUC__) || defined(__clang__)
	return __builtin_clzll(x);
#else
	int n = 0;

	while (!(x >> 63)) {
		x <<= 1;
		n++;
	}
	return n;
#endif
}

/* The nearest double to w * 10^q, w > 0, with the 128-bit t of 10^q
 * (Eisel and Lemire's method, with the error bound written out):
 *   x = w * 10^q = X * 2^(e - lz), X = wn * (t + delta), wn = w * 2^lz in
 *   [2^63, 2^64), delta in [0, 1) (0 when t is exact), so X is in
 *   [P, P + 2^64) where P = wn * t, the 192-bit product, in [2^190, 2^192).
 * Its top 53 bits are the significand, and X rounds the same way as P
 * unless the 64 bits below the round bit could carry into it, or P is a
 * tie: then nothing is answered.  Subnormal and infinite results are not
 * answered either. */
static int
up_eisel_lemire(uint64_t w, int64_t q, double *out)
{
	uint64_t wn, h1, h0, l1, l0, p2, p1, p0, m, rest, half, bits;
	int lz, shift, up, exact, bump;
	int64_t e2, biased;

	if (q < UP_POW10_MIN || q > UP_POW10_MAX) {
		return 0;
	}
	lz = up_leading_zeros(w);
	wn = w << lz;
	up_mul64(wn, up_pow10[q - UP_POW10_MIN].hi, &h1, &h0);
	up_mul64(wn, up_pow10[q - UP_POW10_MIN].lo, &l1, &l0);
	p0 = l0;
	p1 = h0 + l1;
	p2 = h1 + (p1 < h0);
	exact = q >= 0 && q <= UP_POW10_EXACT_MAX;
	shift = 10 + (int)(p2 >> 63);	/* the significand: p2 >> shift, 53 bits */
	m = p2 >> shift;
	rest = p2 & ((1ULL << shift) - 1);	/* with p1 and p0, the bits below it */
	half = 1ULL << (shift - 1);	/* with p1 = p0 = 0, the round bit alone */
	if (rest > half || (rest == half && (p1 | p0))) {
		up = 1;	/* above the tie: so is X >= P */
	} else if (exact ? rest < half : rest < half - 1 || (rest == half - 1 && p1 != UINT64_MAX)) {
		up = 0;	/* below the tie, and so is P + 2^64 */
	} else {
		return 0;	/* a tie, or too close to one */
	}
	/* x = m * 2^e2 before rounding, with m in [2^52, 2^53) */
	e2 = (int64_t)shift + 128 + up_pow10[q - UP_POW10_MIN].e - lz;
	if (e2 + 52 + DOUBLE_BIAS < 1) {
		return 0;	/* subnormal */
	}
	m += (uint64_t)up;
	bump = m == 1ULL << 53;
	if (bump) {
		m >>= 1;
	}
	biased = e2 + bump + 52 + DOUBLE_BIAS;
	if (biased > 2046) {
		return 0;	/* infinite */
	}
	bits = ((uint64_t)biased << 52) | (m & ((1ULL << 52) - 1));
	memcpy(out, &bits, sizeof bits);
	return 1;
}

int
up_decimal_to_double(uint64_t w, int64_t q, int truncated, double *out)
{
	double low, high;

	if (w == 0) {
		return 0;
	}
	if (truncated) {
		/* the decimal is in (w, w + 1) * 10^q: both ends must round alike */
		if (w == UINT64_MAX || !up_decimal_to_double(w, q, 0, &low) || !up_decimal_to_double(w + 1, q, 0, &high)
		 || memcmp(&low, &high, sizeof low) != 0) {
			return 0;
		}
		*out = low;
		return 1;
	}
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0
	/* Clinger's fast path: w and 10^|q| are exact doubles, and one IEEE
	 * operation rounds once, to nearest, ties to even, as Pharo's asFloat */
	if (w <= 1ULL << 53 && q >= -22 && q <= 22) {
		*out = q >= 0 ? (double)w * up_exact_pow10[q] : (double)w / up_exact_pow10[-q];
		return 1;
	}
#endif
	return up_eisel_lemire(w, q, out);
}

static int
up_is_digit(unsigned char c)
{
	return c >= '0' && c <= '9';
}

/* The Integer of the digits s[from .. to-1] times 10^exponent, negated when
 * neg, if its magnitude is at most integer_max */
static int
up_integer_result(const unsigned char *s, size_t from, size_t to, int neg, uint64_t exponent,
	int64_t integer_max, size_t end, up_number *result)
{
	uint64_t v = 0, max = integer_max < 0 ? 0 : (uint64_t)integer_max, d;
	size_t i;

	for (i = from; i < to; i++) {
		d = (uint64_t)(s[i] - '0');
		if (v > (max - d) / 10) {
			return 0;
		}
		v = v * 10 + d;
	}
	for (; v && exponent; exponent--) {
		if (v > max / 10) {
			return 0;
		}
		v *= 10;
	}
	result->kind = UP_NUMBER_INTEGER;
	result->integer = neg ? -(int64_t)v : (int64_t)v;
	result->real = 0.0;
	result->end = end;
	return 1;
}

int
up_parse_number(const unsigned char *s, size_t start, size_t limit, int mode,
	int64_t max_exponent, int64_t integer_max, up_number *result)
{
	size_t p = start, int_start, int_end, frac_start = 0, frac_end = 0, e, i;
	int neg = 0, fraction = 0, has_exponent = 0, exponent_neg = 0, truncated = 0, count = 0;
	uint64_t exponent = 0, w = 0, d;
	int64_t q = 0;
	double real;

	if (start > limit || (mode != UP_PARSE_NUMBER && mode != UP_PARSE_INTEGER)) {
		return 0;
	}
	/* the sign (peekSignIsMinus: no plus sign) and the digits; a '_' next to
	 * digits is Pharo 13 to 15's separator, or its error, and 12's end */
	if (p < limit && s[p] == '-') {
		neg = 1;
		p++;
	}
	if (p >= limit || !up_is_digit(s[p])) {
		return 0;
	}
	int_start = p;
	while (p < limit && up_is_digit(s[p])) {
		p++;
	}
	int_end = p;
	if (p < limit && s[p] == '_') {
		return 0;
	}
	if (mode == UP_PARSE_INTEGER) {
		return up_integer_result(s, int_start, int_end, neg, 0, integer_max, p, result);
	}
	if (p < limit && s[p] == 'r') {
		return 0;	/* a radix */
	}
	if (p < limit && s[p] == '.') {
		if (p + 1 < limit && up_is_digit(s[p + 1])) {
			frac_start = ++p;
			while (p < limit && up_is_digit(s[p])) {
				p++;
			}
			frac_end = p;
			if (p < limit && s[p] == '_') {
				return 0;
			}
			fraction = 1;
		} else if (p + 1 < limit && s[p + 1] == '_') {
			return 0;
		} else {
			/* the point is not part of the number: the Integer, before it
			 * (readNumberWithFractionPart...: no exponent, no scale) */
			return up_integer_result(s, int_start, int_end, neg, 0, integer_max, p, result);
		}
	}
	/* readExponent: a letter of 'edq', an optional '-', digits; without
	 * digits the letter (and the '-') are not consumed */
	if (p < limit && (s[p] == 'e' || s[p] == 'd' || s[p] == 'q')) {
		e = p + 1;
		if (e < limit && s[e] == '-') {
			exponent_neg = 1;
			e++;
		}
		if (e < limit && s[e] == '_') {
			return 0;
		}
		if (e < limit && up_is_digit(s[e])) {
			for (; e < limit && up_is_digit(s[e]); e++) {
				if (exponent > 100000000) {
					return 0;	/* far beyond any Float */
				}
				exponent = exponent * 10 + (uint64_t)(s[e] - '0');
			}
			if (e < limit && s[e] == '_') {
				return 0;
			}
			if (max_exponent < 0 || exponent > (uint64_t)max_exponent) {
				return 0;	/* Pharo's error: 'Exponent is larger than ...' */
			}
			has_exponent = 1;
			p = e;
		} else {
			exponent_neg = 0;
		}
	}
	/* readScaleWithDefaultNumberOfDigits:, after no exponent: a ScaledDecimal,
	 * or not, as the characters after the 's' decide */
	if (!has_exponent && p < limit && s[p] == 's') {
		return 0;
	}
	if (!fraction) {
		if (exponent_neg && exponent) {
			return 0;	/* an Integer or a Float, as each Pharo decides */
		}
		return up_integer_result(s, int_start, int_end, neg, exponent, integer_max, p, result);
	}
	/* a Float: the first 19 significant digits in w, the value w * 10^q,
	 * truncated when a dropped digit is not 0 */
	for (i = int_start; i < frac_end; i++) {
		int in_fraction;

		if (i == int_end) {
			i = frac_start;
		}
		in_fraction = i >= frac_start;
		d = (uint64_t)(s[i] - '0');
		if (count < 19) {
			if (w || d) {
				w = w * 10 + d;
				count++;
			}
			q -= in_fraction;
		} else {
			truncated |= d != 0;
			q += !in_fraction;
		}
	}
	q += exponent_neg ? -(int64_t)exponent : (int64_t)exponent;
	if (w == 0) {
		real = 0.0;	/* makeFloatFromMantissa:exponent:base: of 0 */
	} else if (!up_decimal_to_double(w, q, truncated, &real)) {
		return 0;
	}
	result->kind = UP_NUMBER_FLOAT;
	result->integer = 0;
	result->real = neg ? -real : real;	/* -0.0 for a negative zero, as Float negativeZero */
	result->end = p;
	return 1;
}


/*** SHA-256 blocks ***/

/* The round constants of FIPS 180-4, 4.2.2: the first 32 bits of the
 * fractional parts of the cube roots of the first 64 primes (Pharo's
 * SHA256 class>>#roundConstants) */
static const uint32_t up_sha256_k[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define UP_ROTR32(v, n) (((v) >> (n)) | ((v) << (32 - (n))))

void
up_sha256_blocks(uint32_t state[8], const unsigned char *bytes, size_t blocks)
{
	uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2;
	size_t block;
	int i;

	for (block = 0; block < blocks; block++, bytes += 64) {
		/* the message schedule (6.2.2, step 1): big-endian words, in any
		 * byte order of the machine */
		for (i = 0; i < 16; i++) {
			w[i] = ((uint32_t)bytes[4 * i] << 24) | ((uint32_t)bytes[4 * i + 1] << 16)
				| ((uint32_t)bytes[4 * i + 2] << 8) | (uint32_t)bytes[4 * i + 3];
		}
		for (i = 16; i < 64; i++) {
			uint32_t s0 = UP_ROTR32(w[i - 15], 7) ^ UP_ROTR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
			uint32_t s1 = UP_ROTR32(w[i - 2], 17) ^ UP_ROTR32(w[i - 2], 19) ^ (w[i - 2] >> 10);

			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		a = state[0]; b = state[1]; c = state[2]; d = state[3];
		e = state[4]; f = state[5]; g = state[6]; h = state[7];
		for (i = 0; i < 64; i++) {
			t1 = h + (UP_ROTR32(e, 6) ^ UP_ROTR32(e, 11) ^ UP_ROTR32(e, 25))
				+ ((e & f) ^ (~e & g)) + up_sha256_k[i] + w[i];
			t2 = (UP_ROTR32(a, 2) ^ UP_ROTR32(a, 13) ^ UP_ROTR32(a, 22))
				+ ((a & b) ^ (a & c) ^ (b & c));
			h = g; g = f; f = e; e = d + t1;
			d = c; c = b; b = a; a = t1 + t2;
		}
		state[0] += a; state[1] += b; state[2] += c; state[3] += d;
		state[4] += e; state[5] += f; state[6] += g; state[7] += h;
	}
}

#undef UP_ROTR32
