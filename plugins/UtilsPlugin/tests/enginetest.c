/* enginetest.c -- the tests of the engine of the UtilsPlugin (upEngine.h),
 * without a VM.  run-c-tests.sh builds it with ../src/engine/upEngine.c and
 * the references of the generators: knuthref.o, Knuth's rng-double.c
 * compiled on its own (its main renamed by the command line), and
 * vignaref.c, Vigna's splitmix64.c with its own names and a setter of its
 * state.
 *
 *   enginetest [--vectors]
 *
 * prints "<n> checks, 0 failures" and exits 0 when every check passed;
 * --vectors prints instead the reference values of the Smalltalk tests (the
 * first fractions of some seeds of Knuth's generator, as hexadecimal bits,
 * and the outputs of some seeds of SplitMix64).
 */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "upEngine.h"

/* knuthref.c: rng-double.c as Knuth wrote it, with its globals */
extern double ran_u[];
extern double *ranf_arr_ptr;
extern void ranf_start(long seed);
extern double ranf_arr_cycle(void);
#define ranf_arr_next() (*ranf_arr_ptr >= 0 ? *ranf_arr_ptr++ : ranf_arr_cycle())

/* vignaref.c: splitmix64.c as Vigna wrote it, with its static state */
extern void vigna_ref_seed(uint64_t seed);
extern uint64_t vigna_ref_next(void);

static long checks, failures;

static void
check(int ok, const char *what, long detail)
{
	checks++;
	if (!ok) {
		failures++;
		if (failures <= 20) {
			fprintf(stderr, "FAIL %s (%ld)\n", what, detail);
		}
	}
}

static uint64_t
bits(double d)
{
	uint64_t u;

	memcpy(&u, &d, sizeof u);
	return u;
}

static uint64_t rng = 0x9E3779B97F4A7C15ULL;

static uint64_t
next64(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return rng;
}


/*** Knuth's generator ***/

/* The generator of the image, as the glue drives it: state, buffer and
 * cursor (1-based) */
typedef struct {
	double state[UP_KNUTH_KK];
	double buffer[UP_KNUTH_QUALITY];
	int cursor;
} Gen;

static void
genStart(Gen *g, int64_t seed)
{
	up_knuth_start(seed, g->state);
	g->buffer[0] = -1;
	g->cursor = 1;
}

static double
genNext(Gen *g)
{
	if (g->buffer[g->cursor - 1] < 0) {
		up_knuth_cycle(g->state, g->buffer);
		g->cursor = 1;
	}
	return g->buffer[g->cursor++ - 1];
}

static void
testKnuth(void)
{
	static const int64_t seeds[] = { 0, 1, 2, 310952, 314159, 0x3fffffff, 0x40000000, -1, -310952, 123456789012LL };
	static Gen a, b;
	char text[64];
	size_t s, t;
	int i;

	snprintf(text, sizeof text, "%.20f", up_knuth_selftest());
	check(strcmp(text, "0.36410514377569680455") == 0, "Knuth's check of ranf_array", 0);

	/* each seed against Knuth's ranf_arr_next, two generators interleaved */
	for (s = 0; s < sizeof seeds / sizeof seeds[0]; s++) {
		t = (s + 1) % (sizeof seeds / sizeof seeds[0]);
		genStart(&a, seeds[s]);
		genStart(&b, seeds[t]);
		ranf_start((long)seeds[s]);
		for (i = 0; i < 25000; i++) {
			double x = genNext(&a), y = ranf_arr_next();

			check(bits(x) == bits(y), "the sequence of a seed", (long)s * 100000 + i);
			check(x >= 0 && x < 1, "a fraction in [0, 1)", i);
			if (i % 7 == 0) {
				(void)genNext(&b);
			}
		}
		/* a generator seeded again starts over */
		genStart(&a, seeds[s]);
		ranf_start((long)seeds[s]);
		for (i = 0; i < 300; i++) {
			check(bits(genNext(&a)) == bits(ranf_arr_next()), "a seed again", i);
		}
	}
	/* only the low 30 bits of the seed count */
	genStart(&a, 5);
	genStart(&b, 5 + 0x40000000LL * 3);
	for (i = 0; i < 500; i++) {
		check(bits(genNext(&a)) == bits(genNext(&b)), "the low 30 bits of the seed", i);
	}
}

static void
printVectors(void)
{
	static const int64_t seeds[] = { 0, 310952, 314159, 0x3fffffff };
	static Gen g;
	size_t s;
	int i;

	for (s = 0; s < sizeof seeds / sizeof seeds[0]; s++) {
		genStart(&g, seeds[s]);
		printf("seed %lld:", (long long)seeds[s]);
		for (i = 1; i <= 205; i++) {
			double x = genNext(&g);

			if (i <= 3 || i == 100 || i == 101 || i == 205) {
				printf(" %d=16r%016llX", i, (unsigned long long)bits(x));
			}
		}
		printf("\n");
	}
	printf("selftest %.20f\n", up_knuth_selftest());
}


/*** Vigna's SplitMix64 ***/

/* The output of the state s, written out from Vigna's next() */
static uint64_t
mix(uint64_t z)
{
	z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
	z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
	return z ^ (z >> 31);
}

static void
testSplitMix64(void)
{
	/* the first outputs of the seeds 0 and 1234567, and of 2^64 - 1 and
	 * 2^64 - gamma (the state wraps around: its first output is that of
	 * the state 0, mix(0) = 0); splitmix64.c compiled as it is (x = 0)
	 * answers the first row */
	static const struct { uint64_t seed, outputs[3], hundredth; } known[] = {
		{ 0, { 0xe220a8397b1dcdafULL, 0x6e789e6aa1b965f4ULL, 0x06c45d188009454fULL }, 0x3505b7796bd1a506ULL },
		{ 1234567, { 0x599ed017fb08fc85ULL, 0x2c73f08458540fa5ULL, 0x883ebce5a3f27c77ULL }, 0xf05866001d65775fULL },
		{ 0xffffffffffffffffULL, { 0xe4d971771b652c20ULL, 0xe99ff867dbf682c9ULL, 0x382ff84cb27281e9ULL }, 0xe6d6332a04aaf1c0ULL },
		{ 0x61c8864680b583ebULL, { 0, 0xe220a8397b1dcdafULL, 0x6e789e6aa1b965f4ULL }, 0xdc4c613d9eba2304ULL },
	};
	static uint64_t buffer[1000], again[1000];
	uint64_t a, b, s, z, seed, before;
	size_t k, n;
	int i, round;

	for (k = 0; k < sizeof known / sizeof known[0]; k++) {
		s = known[k].seed;
		for (i = 1; i <= 100; i++) {
			z = up_splitmix64_next(&s);
			if (i <= 3) {
				check(z == known[k].outputs[i - 1], "a known output of SplitMix64", (long)(k * 1000 + i));
			}
		}
		check(z == known[k].hundredth, "the hundredth output of a seed", (long)k);
		check(s == known[k].seed + 100 * UP_SPLITMIX64_GAMMA, "the state after 100 outputs", (long)k);
	}

	/* seeds against splitmix64.c, two generators interleaved, and the
	 * output n of the seed s is mix(s + n * gamma), modulo 2^64 */
	for (round = 0; round < 64; round++) {
		seed = round < 4 ? (uint64_t)round - 2 : next64();
		a = seed;
		b = ~seed;
		vigna_ref_seed(seed);
		for (i = 1; i <= 20000; i++) {
			z = up_splitmix64_next(&a);
			check(z == vigna_ref_next(), "SplitMix64 against splitmix64.c", (long)round * 100000 + i);
			check(z == mix(seed + (uint64_t)i * UP_SPLITMIX64_GAMMA), "the output n is mix(seed + n gamma)", i);
			if (i % 3 == 0) {
				(void)up_splitmix64_next(&b);
			}
		}
		check(a == seed + 20000 * UP_SPLITMIX64_GAMMA, "the state is seed + n gamma", round);
	}

	/* fill: the outputs of next, in order, and the same final state */
	for (round = 0; round < 200; round++) {
		seed = next64();
		n = (size_t)(next64() % 1000);
		a = b = seed;
		up_splitmix64_fill(&a, buffer, n);
		for (k = 0; k < n; k++) {
			again[k] = up_splitmix64_next(&b);
		}
		check(a == b && memcmp(buffer, again, n * sizeof buffer[0]) == 0, "fill is next n times", round);
	}
	/* nothing to fill: the state stays */
	a = before = 77;
	up_splitmix64_fill(&a, buffer, 0);
	check(a == before, "fill of 0 outputs", 0);

	/* the fraction: the top 53 bits, exactly, in [0, 1) */
	check(up_splitmix64_fraction(0) == 0 && !signbit(up_splitmix64_fraction(0)), "the fraction of 0 is +0", 0);
	check(up_splitmix64_fraction(0xffffffffffffffffULL) == 1 - ldexp(1, -53), "the largest fraction is 1 - 2^-53", 0);
	check(up_splitmix64_fraction(0x7ffULL) == 0, "the low 11 bits do not count", 0);
	check(up_splitmix64_fraction(1ULL << 11) == ldexp(1, -53), "the smallest fraction is 2^-53", 0);
	s = 0;
	for (i = 0; i < 100000; i++) {
		z = up_splitmix64_next(&s);
		check(up_splitmix64_fraction(z) == ldexp((double)(z >> 11), -53) && up_splitmix64_fraction(z) < 1,
			"a fraction is (z >> 11) 2^-53", i);
	}
}

static void
printSplitMix64Vectors(void)
{
	static const uint64_t seeds[] = { 0, 1, 1234567, 0xffffffffffffffffULL, 0x61c8864680b583ebULL };
	size_t k;
	uint64_t s, z;
	int i;

	for (k = 0; k < sizeof seeds / sizeof seeds[0]; k++) {
		s = seeds[k];
		printf("splitmix64 seed 16r%016llX:", (unsigned long long)seeds[k]);
		for (i = 1; i <= 1000; i++) {
			z = up_splitmix64_next(&s);
			if (i <= 3 || i == 100 || i == 1000) {
				printf(" %d=16r%016llX", i, (unsigned long long)z);
			}
		}
		printf(" fraction1=16r%016llX\n", (unsigned long long)bits(up_splitmix64_fraction(mix(seeds[k] + UP_SPLITMIX64_GAMMA))));
	}
}


/*** Splitting ***/

/* The model of the inclusive split: the fields between delimiters, the
 * last one dropped when empty */
static size_t
modelInclusive(const unsigned char *s, size_t n, const unsigned char *set, size_t *starts, size_t *lengths)
{
	size_t count = 0, start = 0, i;

	for (i = 0; i <= n; i++) {
		if (i == n || set[s[i]]) {
			if (i < n || i > start) {
				starts[count] = start;
				lengths[count] = i - start;
				count++;
			}
			start = i + 1;
		}
	}
	return count;
}

static size_t
modelExclusive(const unsigned char *s, size_t n, const unsigned char *set, size_t *starts, size_t *lengths)
{
	size_t count = 0, i = 0, start;

	while (i < n) {
		while (i < n && set[s[i]]) {
			i++;
		}
		if (i == n) {
			break;
		}
		start = i;
		while (i < n && !set[s[i]]) {
			i++;
		}
		starts[count] = start;
		lengths[count] = i - start;
		count++;
	}
	return count;
}

static size_t
engineSplit(const unsigned char *s, size_t n, const unsigned char *set, int inclusive, size_t *starts, size_t *lengths)
{
	up_splitter it;
	size_t count = 0;

	up_split_init(&it, s, n, set, inclusive);
	while (up_split_next(&it, &starts[count], &lengths[count])) {
		count++;
	}
	return count;
}

/* The pieces of s split by delims, as "[a][][b]" */
static void
render(const char *s, size_t n, const char *delims, int inclusive, char *out)
{
	unsigned char set[256];
	size_t starts[64], lengths[64], count, i;

	up_byte_set(set, (const unsigned char *)delims, strlen(delims));
	count = engineSplit((const unsigned char *)s, n, set, inclusive, starts, lengths);
	*out = 0;
	for (i = 0; i < count; i++) {
		strcat(out, "[");
		strncat(out, s + starts[i], lengths[i]);
		strcat(out, "]");
	}
}

static void
testSplit(void)
{
	static const struct { const char *s, *d; int inclusive; const char *pieces; } cases[] = {
		{ "", "\n", 0, "" },
		{ "", "\n", 1, "" },
		{ "abc", " ", 0, "[abc]" },
		{ "abc", " ", 1, "[abc]" },
		{ "\n", "\n", 0, "" },
		{ "\n", "\n", 1, "[]" },
		{ "\n\n", "\n", 1, "[][]" },
		{ "a\n", "\n", 1, "[a]" },
		{ "a\n\n", "\n", 1, "[a][]" },
		{ "\na", "\n", 1, "[][a]" },
		{ "a\n\nb", "\n", 1, "[a][][b]" },
		{ "a\n\nb", "\n", 0, "[a][b]" },
		{ "hello\nworld", "\r\n", 0, "[hello][world]" },
		{ "a\r\nb", "\r\n", 1, "[a][][b]" },
		{ "  a  b ", " ", 0, "[a][b]" },
		{ "  a  b ", " ", 1, "[][][a][][b]" },
		{ "a,b;c", ",;", 0, "[a][b][c]" },
		{ "abc", "", 0, "[abc]" },
		{ "abc", "", 1, "[abc]" },
	};
	unsigned char s[40], set[256], copy[41], delims[4];
	size_t a1[41], b1[41], a2[41], b2[41], n, nd, count, model, i, k;
	char out[256], *save, *token;
	int round, inclusive, same;

	for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		render(cases[i].s, strlen(cases[i].s), cases[i].d, cases[i].inclusive, out);
		check(strcmp(out, cases[i].pieces) == 0, cases[i].s, (long)i);
		if (strcmp(out, cases[i].pieces) != 0) {
			fprintf(stderr, "  '%s' by '%s' %d: %s, not %s\n", cases[i].s, cases[i].d, cases[i].inclusive, out, cases[i].pieces);
		}
	}
	/* NUL is an ordinary byte */
	{
		size_t st[8], ln[8];

		up_byte_set(set, (const unsigned char *)"\n", 1);
		count = engineSplit((const unsigned char *)"a\0b\nc", 5, set, 0, st, ln);
		check(count == 2 && ln[0] == 3 && ln[1] == 1, "NUL inside a piece: lengths", (long)count);
		up_byte_set(set, (const unsigned char *)"\0", 1);
		count = engineSplit((const unsigned char *)"a\0b\0", 4, set, 1, st, ln);
		check(count == 2 && ln[0] == 1 && ln[1] == 1, "NUL as a delimiter", (long)count);
	}

	/* random strings over a few bytes, against the models, and the
	 * exclusive split against strtok_r(3) when there is no NUL */
	for (round = 0; round < 200000; round++) {
		static const unsigned char alphabet[] = { 'a', 'b', '\n', '\r', ' ', 0 };
		n = next64() % 24;
		for (i = 0; i < n; i++) {
			s[i] = alphabet[next64() % sizeof alphabet];
		}
		nd = next64() % 4;
		for (i = 0; i < nd; i++) {
			delims[i] = alphabet[2 + next64() % 4];
		}
		up_byte_set(set, delims, nd);
		inclusive = (int)(next64() & 1);
		count = engineSplit(s, n, set, inclusive, a1, b1);
		model = inclusive ? modelInclusive(s, n, set, a2, b2) : modelExclusive(s, n, set, a2, b2);
		same = count == model;
		for (k = 0; same && k < count; k++) {
			same = a1[k] == a2[k] && b1[k] == b2[k];
		}
		check(same, inclusive ? "inclusive against the model" : "exclusive against the model", round);
		if (!inclusive && memchr(s, 0, n) == NULL && memchr(delims, 0, nd) == NULL) {
			char d[5];

			memcpy(copy, s, n);
			copy[n] = 0;
			memcpy(d, delims, nd);
			d[nd] = 0;
			k = 0;
			same = 1;
			for (token = strtok_r((char *)copy, d, &save); token; token = strtok_r(NULL, d, &save)) {
				same = same && k < count && (size_t)(token - (char *)copy) == a1[k] && strlen(token) == b1[k];
				k++;
			}
			check(same && k == count, "exclusive against strtok_r", round);
		}
	}
}


/*** Bezier curves ***/

/* The textbook scheme: repeated linear interpolation */
static void
textbook(const double *xs, const double *ys, size_t n, double t, double *qx, double *qy)
{
	double x[32], y[32];
	size_t r, i;

	memcpy(x, xs, n * sizeof(double));
	memcpy(y, ys, n * sizeof(double));
	for (r = 1; r < n; r++) {
		for (i = 0; i < n - r; i++) {
			x[i] = (1 - t) * x[i] + t * x[i + 1];
			y[i] = (1 - t) * y[i] + t * y[i + 1];
		}
	}
	*qx = x[0];
	*qy = y[0];
}

static double
uniform(void)
{
	return (double)(next64() >> 11) / 9007199254740992.0;
}

static void
testBezier(void)
{
	double xs[32], ys[32], qx, qy, rx, ry, t, scale;
	size_t n, k;
	int round;

	/* one point: itself */
	xs[0] = 3.5;
	ys[0] = -2;
	up_bezier(xs, ys, 1, 0.25, &qx, &qy);
	check(qx == 3.5 && qy == -2, "one control point", 0);
	/* a segment */
	xs[1] = 7.5;
	ys[1] = 2;
	up_bezier(xs, ys, 2, 0.5, &qx, &qy);
	check(qx == 5.5 && qy == 0, "the middle of a segment", 0);
	/* NaN in, NaN out */
	up_bezier(xs, ys, 2, NAN, &qx, &qy);
	check(isnan(qx) && isnan(qy), "a NaN parameter", 0);

	for (round = 0; round < 100000; round++) {
		n = 1 + next64() % 16;
		scale = ldexp(1, (int)(next64() % 40) - 20);
		for (k = 0; k < n; k++) {
			xs[k] = (uniform() * 2 - 1) * scale;
			ys[k] = (uniform() * 2 - 1) * scale;
		}
		up_bezier(xs, ys, n, 0.0, &qx, &qy);
		check(bits(qx) == bits(xs[0]) && bits(qy) == bits(ys[0]), "t = 0 is the first point", round);
		up_bezier(xs, ys, n, 1.0, &qx, &qy);
		check(qx == xs[n - 1] && qy == ys[n - 1], "t = 1 is the last point", round);
		t = uniform();
		up_bezier(xs, ys, n, t, &qx, &qy);
		textbook(xs, ys, n, t, &rx, &ry);
		check(fabs(qx - rx) <= 1e-11 * scale && fabs(qy - ry) <= 1e-11 * scale, "against the textbook scheme", round);
	}
}


/*** fma ***/

static void
testFma(void)
{
	double tiny = ldexp(1, -60);

	check(up_fma(2, 3, 1) == 7, "2 * 3 + 1", 0);
	/* one rounding: (1 + 2^-60)(1 - 2^-60) - 1 = -2^-120, not 0 */
	check(up_fma(1 + ldexp(1, -52), 1 - ldexp(1, -53), -1) != 0, "one rounding", 0);
	check(up_fma(1 + tiny * 0, 1, -1) == 0 && !signbit(up_fma(1, 1, -1)), "an exact zero is +0", 0);
	check(signbit(up_fma(-0.0, 1, -0.0)), "-0 * 1 + -0 is -0", 0);
	check(isinf(up_fma(1e308, 10, -INFINITY)) && up_fma(1e308, 10, -INFINITY) < 0, "a finite overflow plus -inf", 0);
	check(isnan(up_fma(INFINITY, 0, 1)), "inf * 0", 0);
}


/* The printing of Pharo's SmallInteger>>printOn:base:length:padded: and
 * printStringBase:nDigits:, written plainly: the model of up_print_integer */
static size_t
modelPrint(int64_t value, unsigned base, size_t length, int mode, char *out)
{
	char digits[80];
	size_t n = 0, total, i = 0, k;
	uint64_t m = value < 0 ? 0 - (uint64_t)value : (uint64_t)value;

	do {
		digits[n++] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[m % base];
		m /= base;
	} while (m);
	if (mode == UP_PRINT_EXACT) {
		if (value < 0 || n > length) {
			return 0;
		}
		for (; i < length - n; i++) {
			out[i] = '0';
		}
	} else {
		total = n + (value < 0);
		if (mode == UP_PRINT_SPACES) {
			for (; total < length; total++) {
				out[i++] = ' ';
			}
		}
		if (value < 0) {
			out[i++] = '-';
		}
		if (mode == UP_PRINT_ZEROS) {
			for (; total < length; total++) {
				out[i++] = '0';
			}
		}
	}
	for (k = n; k > 0; k--) {
		out[i++] = digits[k - 1];
	}
	return i;
}

static void
testPrint(void)
{
	static const int64_t special[] = {
		0, 1, -1, 9, 10, -10, 35, 36, 99, 100, 255, 256, 1000000007,
		(int64_t)1 << 60, -((int64_t)1 << 60), ((int64_t)1 << 60) - 1,	/* SmallInteger maxVal + 1, minVal, maxVal */
		INT64_MAX, INT64_MIN, INT64_MIN + 1, 999999999999999999LL, 1000000000000000000LL
	};
	char out[200], expected[200];
	size_t i, n, m, length;
	unsigned base;
	int mode, k;

	for (i = 0; i < sizeof special / sizeof special[0] + 20000; i++) {
		int64_t value = i < sizeof special / sizeof special[0]
			? special[i]
			: (int64_t)(next64() >> (next64() % 64)) * (next64() & 1 ? -1 : 1);
		for (base = 2; base <= 36; base++) {
			for (mode = 0; mode <= 2; mode++) {
				for (k = 0; k < 3; k++) {
					length = k == 0 ? 0 : k == 1 ? next64() % 70 : next64() % 8;
					m = modelPrint(value, base, length, mode, expected);
					n = up_print_integer_size(value, base, length, mode);
					check(n == m, "the size of a printed integer", (long)i);
					if (n == m && n) {
						memset(out, 'x', sizeof out);
						check(up_print_integer(value, base, length, mode, out) == n, "up_print_integer answers its size", (long)i);
						check(memcmp(out, expected, n) == 0 && out[n] == 'x', "the characters of a printed integer", (long)i);
					}
				}
			}
		}
	}
	check(up_print_integer_size(5, 1, 0, 0) == 0 && up_print_integer_size(5, 37, 0, 0) == 0, "bases outside 2 .. 36", 0);
	check(up_print_integer_size(5, 10, 0, 3) == 0, "an unknown mode", 0);
	check(up_print_integer_size(0, 10, 0, UP_PRINT_EXACT) == 0, "0 in no digit", 0);
	check(up_print_integer(-42, 10, 6, UP_PRINT_SPACES, out) == 6 && memcmp(out, "   -42", 6) == 0, "-42 padded with spaces", 0);
	check(up_print_integer(-42, 10, 6, UP_PRINT_ZEROS, out) == 6 && memcmp(out, "-00042", 6) == 0, "-42 padded with zeros", 0);
	check(up_print_integer(255, 16, 4, UP_PRINT_EXACT, out) == 4 && memcmp(out, "00FF", 4) == 0, "255 in four hexadecimal digits", 0);
	check(up_print_integer(-((int64_t)1 << 60), 10, 0, UP_PRINT_SPACES, out) == 20 && memcmp(out, "-1152921504606846976", 20) == 0,
		"SmallInteger minVal", 0);
}


/*** Floats to digits, and decimal numbers ***/

/* ryuref.o: Ryu's d2s.c as Ulf Adams wrote it (src/ryu), rounding ties to
 * even */
extern int d2s_buffered_n(double f, char *result);

static double
fromBits(uint64_t u)
{
	double d;

	memcpy(&d, &u, sizeof d);
	return d;
}

/* Natural numbers of up to BN_LIMBS 32-bit limbs, for the models */
#define BN_LIMBS 112
typedef struct {
	uint32_t d[BN_LIMBS];
	int n;			/* limbs in use; d[n-1] != 0 unless n == 0 */
} bn;

static void
bnTrim(bn *a)
{
	while (a->n > 0 && a->d[a->n - 1] == 0) {
		a->n--;
	}
}

static void
bnSet(bn *a, uint64_t v)
{
	a->d[0] = (uint32_t)v;
	a->d[1] = (uint32_t)(v >> 32);
	a->n = 2;
	bnTrim(a);
}

static void
bnMulSmall(bn *a, uint32_t m)
{
	uint64_t carry = 0;
	int i;

	for (i = 0; i < a->n; i++) {
		carry += (uint64_t)a->d[i] * m;
		a->d[i] = (uint32_t)carry;
		carry >>= 32;
	}
	if (carry) {
		if (a->n >= BN_LIMBS) {
			fprintf(stderr, "bn overflow\n");
			exit(2);
		}
		a->d[a->n++] = (uint32_t)carry;
	}
}

static void
bnShl(bn *a, int bits)
{
	for (; bits >= 16; bits -= 16) {
		bnMulSmall(a, 1u << 16);
	}
	if (bits) {
		bnMulSmall(a, 1u << bits);
	}
}

static void
bnMulPow10(bn *a, int k)
{
	for (; k >= 9; k -= 9) {
		bnMulSmall(a, 1000000000u);
	}
	for (; k > 0; k--) {
		bnMulSmall(a, 10);
	}
}

static int
bnCmp(const bn *a, const bn *b)
{
	int i;

	if (a->n != b->n) {
		return a->n < b->n ? -1 : 1;
	}
	for (i = a->n - 1; i >= 0; i--) {
		if (a->d[i] != b->d[i]) {
			return a->d[i] < b->d[i] ? -1 : 1;
		}
	}
	return 0;
}

static void
bnAdd(bn *a, const bn *b)	/* a += b */
{
	uint64_t carry = 0;
	int i, n = a->n > b->n ? a->n : b->n;

	for (i = 0; i < n; i++) {
		carry += (uint64_t)(i < a->n ? a->d[i] : 0) + (i < b->n ? b->d[i] : 0);
		a->d[i] = (uint32_t)carry;
		carry >>= 32;
	}
	a->n = n;
	if (carry) {
		a->d[a->n++] = (uint32_t)carry;
	}
}

static void
bnSub(bn *a, const bn *b)	/* a -= b, a >= b */
{
	int64_t borrow = 0;
	int i;

	for (i = 0; i < a->n; i++) {
		int64_t t = (int64_t)a->d[i] - (i < b->n ? b->d[i] : 0) - borrow;
		borrow = t < 0;
		a->d[i] = (uint32_t)(t + (borrow << 32));
	}
	bnTrim(a);
}

static uint32_t
bnDivSmall(bn *a, uint32_t m)	/* a /= m, answers the remainder */
{
	uint64_t r = 0;
	int i;

	for (i = a->n - 1; i >= 0; i--) {
		r = (r << 32) | a->d[i];
		a->d[i] = (uint32_t)(r / m);
		r %= m;
	}
	bnTrim(a);
	return (uint32_t)r;
}

/* The decimal digits of a, into out (NUL-terminated); answers their number */
static int
bnDecimal(bn a, char *out)
{
	char tmp[1200];
	int n = 0, i;

	if (a.n == 0) {
		out[0] = '0';
		out[1] = 0;
		return 1;
	}
	while (a.n > 0) {
		uint32_t r = bnDivSmall(&a, 1000000000u);
		for (i = 0; i < 9; i++) {
			tmp[n++] = (char)('0' + r % 10);
			r /= 10;
		}
	}
	while (n > 1 && tmp[n - 1] == '0') {
		n--;
	}
	for (i = 0; i < n; i++) {
		out[i] = tmp[n - 1 - i];
	}
	out[n] = 0;
	return n;
}

/* Pharo's Float>>absPrintExactlyOn:base: for base 10, line by line, with
 * exact integers (a finite v > 0): the model of up_print_float */
static size_t
modelAbsPrint(double v, char *out)
{
	static const uint64_t reciprocalLogBase2 = 0x3FD34413509F79FEULL;	/* 10.0 reciprocalLogBase2 in Pharo */
	uint64_t raw = bits(v), significand = raw & ((1ULL << 52) - 1);
	int biased = (int)((raw >> 52) & 0x7FF), exponent, exp, baseExpEstimate, decPointCount, fixedFormat, d, tc1, tc2;
	int roundingIncludesLimits;
	bn r, s, mPlus, mMinus, t;
	size_t len = 0;
	char e[16];

	if (biased) {
		significand |= 1ULL << 52;
	}
	exponent = ilogb(v);	/* Float>>exponent, subnormals too */
	roundingIncludesLimits = (significand & 1) == 0;
	exp = exponent - 52 < -1074 ? -1074 : exponent - 52;
	baseExpEstimate = (int)ceil((double)exponent * fromBits(reciprocalLogBase2) - 1.0e-10);
	if (exp >= 0) {
		bnSet(&r, significand);
		if (significand != 1ULL << 52) {
			bnShl(&r, exp + 1);
			bnSet(&s, 2);
			bnSet(&mPlus, 1);
			bnShl(&mPlus, exp);
		} else {
			bnShl(&r, exp + 2);
			bnSet(&s, 4);
			bnSet(&mPlus, 1);
			bnShl(&mPlus, exp + 1);
		}
		bnSet(&mMinus, 1);
		bnShl(&mMinus, exp);
	} else {
		if (exp == -1074 || significand != 1ULL << 52) {
			bnSet(&r, significand * 2);
			bnSet(&s, 1);
			bnShl(&s, -exp + 1);
			bnSet(&mPlus, 1);
		} else {
			bnSet(&r, significand * 4);
			bnSet(&s, 1);
			bnShl(&s, -exp + 2);
			bnSet(&mPlus, 2);
		}
		bnSet(&mMinus, 1);
	}
	if (baseExpEstimate >= 0) {
		bnMulPow10(&s, baseExpEstimate);
	} else {
		bnMulPow10(&r, -baseExpEstimate);
		bnMulPow10(&mPlus, -baseExpEstimate);
		bnMulPow10(&mMinus, -baseExpEstimate);
	}
	t = r;
	bnAdd(&t, &mPlus);
	if (bnCmp(&t, &s) > 0 || (roundingIncludesLimits && bnCmp(&t, &s) == 0)) {
		baseExpEstimate++;
	} else {
		bnMulSmall(&r, 10);
		bnMulSmall(&mPlus, 10);
		bnMulSmall(&mMinus, 10);
	}
	fixedFormat = baseExpEstimate >= -3 && baseExpEstimate <= 6;
	if (fixedFormat) {
		decPointCount = baseExpEstimate;
		if (baseExpEstimate <= 0) {
			memcpy(out + len, "0.000000", (size_t)(2 - baseExpEstimate));
			len += (size_t)(2 - baseExpEstimate);
		}
	} else {
		decPointCount = 1;
	}
	for (;;) {
		d = 0;
		while (bnCmp(&r, &s) >= 0) {
			bnSub(&r, &s);
			d++;
		}
		tc1 = bnCmp(&r, &mMinus) < 0 || (roundingIncludesLimits && bnCmp(&r, &mMinus) == 0);
		t = r;
		bnAdd(&t, &mPlus);
		tc2 = bnCmp(&t, &s) > 0 || (roundingIncludesLimits && bnCmp(&t, &s) == 0);
		if (tc1 || tc2) {
			break;
		}
		out[len++] = (char)(d < 10 ? '0' + d : 'A' + d - 10);
		bnMulSmall(&r, 10);
		bnMulSmall(&mPlus, 10);
		bnMulSmall(&mMinus, 10);
		if (--decPointCount == 0) {
			out[len++] = '.';
		}
	}
	if (tc2) {
		t = r;
		bnShl(&t, 1);
		if (!tc1 || bnCmp(&t, &s) >= 0) {
			d++;
		}
	}
	out[len++] = (char)(d < 10 ? '0' + d : 'A' + d - 10);
	if (decPointCount > 0) {
		for (; decPointCount > 1; decPointCount--) {
			out[len++] = '0';
		}
		out[len++] = '.';
		out[len++] = '0';
	}
	if (!fixedFormat) {
		out[len++] = 'e';
		snprintf(e, sizeof e, "%d", baseExpEstimate - 1);
		memcpy(out + len, e, strlen(e));
		len += strlen(e);
	}
	return len;
}

/* Whether ours and the model print v alike (and nothing is written past the
 * answer); ties counts the Floats where Ryu as written chooses otherwise */
static long floatTies, floatChecked;

static void
checkFloat(double v, long detail)
{
	char ours[UP_PRINT_FLOAT_MAX + 8], model[200], signedOut[UP_PRINT_FLOAT_MAX + 8];
	size_t n, m, k;

	if (!(v > 0) || !isfinite(v)) {
		return;	/* the neighbours of the bounds: 0 and the infinity */
	}
	memset(ours, 'x', sizeof ours);
	n = up_print_float(v, UP_PRINT_ABS, ours);
	m = modelAbsPrint(v, model);
	floatChecked++;
	check(n == m && n < UP_PRINT_FLOAT_MAX && memcmp(ours, model, n) == 0 && ours[n] == 'x', "a Float printed as absPrintExactlyOn:base: 10", detail);
	if (!(n == m && memcmp(ours, model, n) == 0) && failures <= 20) {
		fprintf(stderr, "  %.17g (%016llx): ours %.*s, Pharo's %.*s\n", v, (unsigned long long)bits(v), (int)n, ours, (int)m, model);
	}
	memset(signedOut, 'x', sizeof signedOut);
	k = up_print_float(-v, UP_PRINT_SIGNED, signedOut);
	check(k == n + 1 && signedOut[0] == '-' && memcmp(signedOut + 1, ours, n) == 0 && signedOut[k] == 'x', "a negative Float printed", detail);
	check(up_print_float(v, UP_PRINT_SIGNED, signedOut) == n && memcmp(signedOut, ours, n) == 0, "a positive Float printed", detail);
}

/* The digits and exponent of Ryu's own output ("1.2345E-5") */
static int
ryuDigits(double v, uint64_t *digits, int *exponent)
{
	char out[32];
	int len = d2s_buffered_n(v, out), i, n = 0, e;
	uint64_t m = 0;

	out[len] = 0;
	for (i = 0; i < len && out[i] != 'E'; i++) {
		if (out[i] >= '0' && out[i] <= '9') {
			m = m * 10 + (uint64_t)(out[i] - '0');
			n++;
		}
	}
	e = atoi(out + i + 1);
	*digits = m;
	*exponent = e + 1;	/* 0.d * 10^exponent */
	return n;
}

/* A random finite double > 0: bit patterns, every exponent equally likely */
static double
randomPositiveDouble(void)
{
	uint64_t u;

	do {
		u = next64() & ~(1ULL << 63);
	} while (((u >> 52) & 0x7FF) == 0x7FF || u == 0);
	return fromBits(u);
}

static void
testFloatDigits(long randomModel, long randomRyu)
{
	char out[UP_PRINT_FLOAT_MAX + 8];
	uint64_t digits, ryu;
	int e, ryuE, n, ryuN, k;
	long i;
	double v;

	/* the special values: the bounds, every power of two and its
	 * neighbours, the doubles nearest the powers of ten and theirs */
	checkFloat(fromBits(1), 1);				/* 2^-1074, '5.0e-324' */
	checkFloat(fromBits(2), 2);
	checkFloat(fromBits(3), 3);
	checkFloat(fromBits((1ULL << 52) - 1), 4);		/* the largest subnormal */
	checkFloat(fromBits(1ULL << 52), 5);			/* the smallest normal */
	checkFloat(fromBits((1ULL << 52) + 1), 6);
	checkFloat(fromBits(0x7FEFFFFFFFFFFFFFULL), 7);		/* the largest double */
	checkFloat(fromBits(0x7FEFFFFFFFFFFFFEULL), 8);
	checkFloat(24.3305206298828125, 9);			/* a tie */
	for (k = -1074; k <= 1023; k++) {
		v = ldexp(1.0, k);
		checkFloat(v, k);
		checkFloat(nextafter(v, 0.0), k);
		checkFloat(nextafter(v, INFINITY), k);
	}
	for (k = -325; k <= 308; k++) {
		char decimal[16];
		snprintf(decimal, sizeof decimal, "1e%d", k);
		v = strtod(decimal, NULL);
		if (v > 0 && isfinite(v)) {
			checkFloat(v, k);
			checkFloat(nextafter(v, 0.0), k);
			checkFloat(nextafter(v, INFINITY), k);
		}
	}
	for (i = 1; i <= 20000; i++) {
		checkFloat((double)i / 7.0, i);
		checkFloat((double)i, i);
		checkFloat((double)i / 1000.0, i);
		checkFloat((double)i * 1e15, i);
	}
	check(up_print_float(1.0, UP_PRINT_ABS, out) == 3 && memcmp(out, "1.0", 3) == 0, "1.0", 0);
	check(up_print_float(0.1, UP_PRINT_ABS, out) == 3 && memcmp(out, "0.1", 3) == 0, "0.1", 0);
	check(up_print_float(1e-4, UP_PRINT_ABS, out) == 6 && memcmp(out, "0.0001", 6) == 0, "0.0001", 0);
	check(up_print_float(1e-5, UP_PRINT_ABS, out) == 6 && memcmp(out, "1.0e-5", 6) == 0, "1.0e-5", 0);
	check(up_print_float(123456.0, UP_PRINT_ABS, out) == 8 && memcmp(out, "123456.0", 8) == 0, "123456.0", 0);
	check(up_print_float(1e6, UP_PRINT_ABS, out) == 5 && memcmp(out, "1.0e6", 5) == 0, "1.0e6", 0);
	check(up_print_float(1234567.0, UP_PRINT_ABS, out) == 10 && memcmp(out, "1.234567e6", 10) == 0, "1.234567e6", 0);
	check(up_print_float(1.5e300, UP_PRINT_ABS, out) == 7 && memcmp(out, "1.5e300", 7) == 0, "1.5e300", 0);
	check(up_print_float(100.0, UP_PRINT_ABS, out) == 5 && memcmp(out, "100.0", 5) == 0, "100.0", 0);
	check(up_print_float(fromBits(1), UP_PRINT_ABS, out) == 8 && memcmp(out, "5.0e-324", 8) == 0, "5.0e-324", 0);
	check(up_print_float(24.3305206298828125, UP_PRINT_ABS, out) == 18 && memcmp(out, "24.330520629882813", 18) == 0, "a tie, rounded up", 0);
	check(up_print_float(-0.0, UP_PRINT_SIGNED, out) == 4 && memcmp(out, "-0.0", 4) == 0, "-0.0", 0);
	check(up_print_float(0.0, UP_PRINT_SIGNED, out) == 3 && memcmp(out, "0.0", 3) == 0, "0.0", 0);
	check(up_print_float(0.0, UP_PRINT_ABS, out) == 0 && up_print_float(-0.0, UP_PRINT_ABS, out) == 0, "no zero for absPrint", 0);
	check(up_print_float(-1.5, UP_PRINT_ABS, out) == 0, "no negative for absPrint", 0);
	check(up_print_float(INFINITY, UP_PRINT_SIGNED, out) == 0 && up_print_float(-INFINITY, UP_PRINT_SIGNED, out) == 0
		&& up_print_float(NAN, UP_PRINT_SIGNED, out) == 0 && up_print_float(INFINITY, UP_PRINT_ABS, out) == 0
		&& up_print_float(NAN, UP_PRINT_ABS, out) == 0, "no infinity nor NaN", 0);
	check(up_print_float(1.0, 2, out) == 0 && up_print_float(1.0, -1, out) == 0, "an unknown mode", 0);
	/* random bit patterns, against the model of Pharo's method */
	for (i = 0; i < randomModel; i++) {
		checkFloat(randomPositiveDouble(), i);
	}
	/* many more against Ryu as written: the same digits but at the ties,
	 * which the model then decides */
	for (i = 0; i < randomRyu; i++) {
		v = randomPositiveDouble();
		n = up_float_digits(v, &digits, &e);
		ryuN = ryuDigits(v, &ryu, &ryuE);
		if (n != ryuN || digits != ryu || e != ryuE) {
			floatTies++;
			check(n == ryuN && e == ryuE && digits == ryu + 1, "a tie rounded up where Ryu rounds to even", i);
			checkFloat(v, i);
		}
	}
	/* the decimals printed read back as the same double (glibc's strtod is
	 * correctly rounded) */
	for (i = 0; i < randomRyu / 4; i++) {
		char text[UP_PRINT_FLOAT_MAX + 1];
		size_t len;
		v = randomPositiveDouble();
		len = up_print_float(v, UP_PRINT_ABS, text);
		text[len] = 0;
		check(bits(strtod(text, NULL)) == bits(v), "a Float printed reads back", i);
	}
}

/* A decimal for strtod and for up_parse_number: [-]digits.digits[e[-]digits] */
static size_t
randomDecimal(char *out, int *isFloat)
{
	size_t len = 0;
	int i, n;

	if (next64() % 4 == 0) {
		out[len++] = '-';
	}
	n = next64() % 2 ? 20 : 45;
	n = 1 + (int)(next64() % (uint64_t)n);
	for (i = 0; i < n; i++) {
		out[len++] = (char)('0' + (i == 0 && n > 1 && next64() % 3 ? 1 + next64() % 9 : next64() % 10));
	}
	*isFloat = (int)(next64() % 5 != 0);
	if (*isFloat) {
		out[len++] = '.';
		n = next64() % 2 ? 20 : 45;
	n = 1 + (int)(next64() % (uint64_t)n);
		for (i = 0; i < n; i++) {
			out[len++] = (char)('0' + next64() % 10);
		}
		if (next64() % 2) {
			out[len++] = 'e';
			if (next64() % 2) {
				out[len++] = '-';
			}
			len += (size_t)snprintf(out + len, 8, "%d", (int)(next64() % 360));
		}
	}
	out[len] = 0;
	return len;
}

/* The exact decimal of m * 2^e2 (m > 0), as digits.digits */
static size_t
exactDecimal(uint64_t m, int e2, char *out)
{
	char digits[1200];
	bn a;
	int n, point, i;
	size_t len = 0;

	bnSet(&a, m);
	if (e2 >= 0) {
		bnShl(&a, e2);
		n = bnDecimal(a, digits);
		memcpy(out, digits, (size_t)n);
		memcpy(out + n, ".0", 3);
		return (size_t)n + 2;
	}
	for (i = 0; i < -e2; i++) {
		bnMulSmall(&a, 5);
	}
	n = bnDecimal(a, digits);	/* m * 5^-e2, to be divided by 10^-e2 */
	point = n + e2;			/* digits before the point */
	if (point <= 0) {
		out[len++] = '0';
		out[len++] = '.';
		for (i = 0; i < -point; i++) {
			out[len++] = '0';
		}
		memcpy(out + len, digits, (size_t)n);
		len += (size_t)n;
	} else {
		memcpy(out, digits, (size_t)point);
		len = (size_t)point;
		out[len++] = '.';
		memcpy(out + len, digits + point, (size_t)(n - point));
		len += (size_t)(n - point);
	}
	out[len] = 0;
	return len;
}

/* One comparison with strtod: when up_parse_number answers a Float it is
 * strtod's; answers whether it answered */
static int
checkParsedFloat(const char *text, long detail)
{
	up_number number;
	size_t len = strlen(text);
	double expected = strtod(text, NULL);

	if (!up_parse_number((const unsigned char *)text, 0, len, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number)) {
		return 0;
	}
	check(number.kind == UP_NUMBER_FLOAT && number.end == len && bits(number.real) == bits(expected), "a decimal read as strtod reads it", detail);
	if (!(number.kind == UP_NUMBER_FLOAT && bits(number.real) == bits(expected)) && failures <= 20) {
		fprintf(stderr, "  %s: ours %.17g, strtod %.17g\n", text, number.real, expected);
	}
	return 1;
}

static long parsedNear, answeredNear, parsedRandom, answeredRandom;

static void
testParseValues(long randomCount, long nearCount)
{
	char text[2600], exact[2600];
	long i;
	int isFloat;
	size_t len;
	up_number number;

	for (i = 0; i < randomCount; i++) {
		len = randomDecimal(text, &isFloat);
		if (isFloat) {
			parsedRandom++;
			answeredRandom += checkParsedFloat(text, i);
		} else if (up_parse_number((const unsigned char *)text, 0, len, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number)) {
			long long expected = strtoll(text, NULL, 10);
			check(number.kind == UP_NUMBER_INTEGER && number.integer == expected && number.end == len, "an Integer read as strtoll reads it", i);
		} else {
			/* refused: more than SmallInteger maxVal */
			unsigned long long magnitude;
			errno = 0;
			magnitude = strtoull(text[0] == '-' ? text + 1 : text, NULL, 10);
			check(magnitude > (1ULL << 60) - 1 || errno == ERANGE, "only a large Integer refused", i);
		}
	}
	/* near the ties: the exact midpoint of two doubles (a tie: refused, or
	 * strtod's even), and it cut or changed at its 17th to 40th digit */
	for (i = 0; i < nearCount; i++) {
		double v = randomPositiveDouble();
		uint64_t raw = bits(v), m = raw & ((1ULL << 52) - 1);
		int biased = (int)(raw >> 52), e2, cut;
		size_t first;
		if (biased == 0 || biased >= 2046) {
			continue;
		}
		m |= 1ULL << 52;
		e2 = biased - 1075;
		len = exactDecimal(2 * m + 1, e2 - 1, exact);	/* (v + next) / 2 */
		parsedNear++;
		answeredNear += checkParsedFloat(exact, i);
		for (first = 0; exact[first] == '0' || exact[first] == '.'; first++) {
		}
		cut = 17 + (int)(next64() % 24);
		memcpy(text, exact, len + 1);
		if (first + (size_t)cut + 2 < len) {
			size_t at = first + (size_t)cut;
			if (text[at] == '.') {
				at++;
			}
			switch (next64() % 3) {
			case 0:		/* cut: below the tie */
				text[at] = 0;
				if (!strchr(text, '.') || text[strlen(text) - 1] == '.') {
					strcat(text, strchr(text, '.') ? "0" : ".0");
				}
				break;
			case 1:		/* one more at a digit: above it */
				text[at] = text[at] == '9' ? '9' : (char)(text[at] + 1);
				break;
			default:	/* a digit appended: above it */
				strcat(text, "1");
			}
			parsedNear++;
			answeredNear += checkParsedFloat(text, i);
		}
	}
}

/* One case of the grammar: the text, the mode, then the answer (0: none) */
typedef struct {
	const char *text;
	int mode;
	int kind;			/* 0: refused */
	long long integer;
	double real;
	size_t end;
} parseCase;

static void
testParseGrammar(void)
{
	static const parseCase cases[] = {
		{ "123", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 123, 0, 3 },
		{ "-123", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, -123, 0, 4 },
		{ "-0", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 0, 0, 2 },
		{ "007", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 7, 0, 3 },
		{ "12abc", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 12, 0, 2 },
		{ "12.e5", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 12, 0, 2 },
		{ "12.", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 12, 0, 2 },
		{ "-12.x", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, -12, 0, 3 },
		{ "12 .5", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 12, 0, 2 },
		{ "1e2", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 100, 0, 3 },
		{ "1d2", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 100, 0, 3 },
		{ "1q2", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 100, 0, 3 },
		{ "-3e3", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, -3000, 0, 4 },
		{ "1e", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 1, 0, 1 },
		{ "1e-", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 1, 0, 1 },
		{ "1e+5", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 1, 0, 1 },
		{ "1E5", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 1, 0, 1 },
		{ "1e-0", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 1, 0, 4 },
		{ "1e2s", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 100, 0, 3 },
		{ "0e10000", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 0, 0, 7 },
		{ "1152921504606846975", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 1152921504606846975LL, 0, 19 },
		{ "-1152921504606846975", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, -1152921504606846975LL, 0, 20 },
		{ "115292150460684697e1", UP_PARSE_NUMBER, UP_NUMBER_INTEGER, 1152921504606846970LL, 0, 20 },
		{ "1.5", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 1.5, 3 },
		{ "-1.5", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, -1.5, 4 },
		{ "1.5e2", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 150.0, 5 },
		{ "1.5d2", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 150.0, 5 },
		{ "1.5q-2", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 0.015, 6 },
		{ "1.5e", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 1.5, 3 },
		{ "1.5e-", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 1.5, 3 },
		{ "1.5ex", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 1.5, 3 },
		{ "1.5e+5", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 1.5, 3 },
		{ "1.5E5", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 1.5, 3 },
		{ "1.5e2s2", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 150.0, 5 },
		{ "1.5es", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 1.5, 3 },
		{ "1.5.5", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 1.5, 3 },
		{ "0.1", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 0.1, 3 },
		{ "-0.0", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, -0.0, 4 },
		{ "0.0", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 0.0, 3 },
		{ "-0.000e5", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, -0.0, 8 },
		{ "0.0e99999", UP_PARSE_NUMBER, 0, 0, 0, 0 },		/* above maxExponent */
		{ "2.2250738585072014e-308", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 2.2250738585072014e-308, 23 },
		{ "1.7976931348623157e308", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 1.7976931348623157e308, 22 },
		{ "123456789012345678901234567890.5", UP_PARSE_NUMBER, UP_NUMBER_FLOAT, 0, 123456789012345678901234567890.5, 32 },
		{ "1e-2", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "100e-2", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1.5s2", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1.5s", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1.5sin", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1s", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "16r1F", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1_000", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1._5", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1.5_", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1.5_0", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1e_5", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1e-_5", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1.5e5_", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "_1", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "-_1", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "-", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "abc", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ ".5", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "+5", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "NaN", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "-Infinity", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "1.0e400", UP_PARSE_NUMBER, 0, 0, 0, 0 },		/* infinite: Pharo's code answers */
		{ "1.0e-400", UP_PARSE_NUMBER, 0, 0, 0, 0 },		/* zero */
		{ "4.9e-324", UP_PARSE_NUMBER, 0, 0, 0, 0 },		/* subnormal */
		{ "1.0e10001", UP_PARSE_NUMBER, 0, 0, 0, 0 },		/* Pharo's error */
		{ "1e10000", UP_PARSE_NUMBER, 0, 0, 0, 0 },		/* a LargePositiveInteger */
		{ "1152921504606846976", UP_PARSE_NUMBER, 0, 0, 0, 0 },	/* SmallInteger maxVal + 1 */
		{ "-1152921504606846976", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "99999999999999999999", UP_PARSE_NUMBER, 0, 0, 0, 0 },
		{ "9007199254740993.0", UP_PARSE_NUMBER, 0, 0, 0, 0 },	/* 2^53 + 1: a tie */
		{ "12.5", UP_PARSE_INTEGER, UP_NUMBER_INTEGER, 12, 0, 2 },
		{ "-7x", UP_PARSE_INTEGER, UP_NUMBER_INTEGER, -7, 0, 2 },
		{ "1e5", UP_PARSE_INTEGER, UP_NUMBER_INTEGER, 1, 0, 1 },
		{ "16r1F", UP_PARSE_INTEGER, UP_NUMBER_INTEGER, 16, 0, 2 },
		{ "007", UP_PARSE_INTEGER, UP_NUMBER_INTEGER, 7, 0, 3 },
		{ "-0", UP_PARSE_INTEGER, UP_NUMBER_INTEGER, 0, 0, 2 },
		{ "_5", UP_PARSE_INTEGER, 0, 0, 0, 0 },
		{ "5_", UP_PARSE_INTEGER, 0, 0, 0, 0 },
		{ "5_0", UP_PARSE_INTEGER, 0, 0, 0, 0 },
		{ "-", UP_PARSE_INTEGER, 0, 0, 0, 0 },
		{ "+5", UP_PARSE_INTEGER, 0, 0, 0, 0 },
		{ "x", UP_PARSE_INTEGER, 0, 0, 0, 0 },
		{ "1152921504606846976", UP_PARSE_INTEGER, 0, 0, 0, 0 },
	};
	up_number number;
	size_t i;

	for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		const parseCase *c = &cases[i];
		int answered = up_parse_number((const unsigned char *)c->text, 0, strlen(c->text), c->mode, 10000, (1LL << 60) - 1, &number);
		int ok = c->kind == 0
			? !answered
			: answered && number.kind == c->kind && number.end == c->end
				&& (c->kind == UP_NUMBER_INTEGER ? number.integer == c->integer : bits(number.real) == bits(c->real));
		check(ok, "a case of the grammar", (long)i);
		if (!ok && failures <= 20) {
			fprintf(stderr, "  %s (mode %d): answered %d, kind %d, integer %lld, real %.17g, end %zu\n",
				c->text, c->mode, answered, answered ? number.kind : 0, answered ? (long long)number.integer : 0,
				answered ? number.real : 0.0, answered ? number.end : 0);
		}
	}
	/* start and limit: a number inside a text, and one cut by the limit */
	check(up_parse_number((const unsigned char *)"xx12.5yy", 2, 8, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number)
		&& number.kind == UP_NUMBER_FLOAT && number.real == 12.5 && number.end == 6, "a number inside a text", 0);
	check(up_parse_number((const unsigned char *)"12.5e5", 0, 4, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number)
		&& number.real == 12.5 && number.end == 4, "a limit before the exponent", 0);
	check(up_parse_number((const unsigned char *)"12.5e5", 0, 5, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number)
		&& number.real == 12.5 && number.end == 4, "a limit after the exponent letter", 0);
	check(up_parse_number((const unsigned char *)"12.5", 0, 3, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number)
		&& number.kind == UP_NUMBER_INTEGER && number.integer == 12 && number.end == 2, "a limit after the point", 0);
	check(up_parse_number((const unsigned char *)"12_", 0, 2, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number)
		&& number.integer == 12 && number.end == 2, "a '_' beyond the limit", 0);
	check(!up_parse_number((const unsigned char *)"12", 3, 2, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number), "a start beyond the limit", 0);
	check(!up_parse_number((const unsigned char *)"12", 2, 2, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number), "nothing to read", 0);
	check(!up_parse_number((const unsigned char *)"12", 0, 2, 2, 10000, (1LL << 60) - 1, &number), "an unknown mode", 0);
	/* the setting maxExponent, and the 30-bit SmallIntegers */
	check(!up_parse_number((const unsigned char *)"1.0e6", 0, 5, UP_PARSE_NUMBER, 5, (1LL << 60) - 1, &number), "an exponent above maxExponent", 0);
	check(up_parse_number((const unsigned char *)"1.0e5", 0, 5, UP_PARSE_NUMBER, 5, (1LL << 60) - 1, &number) && number.real == 1e5, "an exponent at maxExponent", 0);
	check(!up_parse_number((const unsigned char *)"1.0e0", 0, 5, UP_PARSE_NUMBER, -1, (1LL << 60) - 1, &number), "a negative maxExponent", 0);
	check(!up_parse_number((const unsigned char *)"1073741824", 0, 10, UP_PARSE_NUMBER, 10000, (1LL << 30) - 1, &number), "beyond a 30-bit SmallInteger", 0);
	check(up_parse_number((const unsigned char *)"1073741823", 0, 10, UP_PARSE_NUMBER, 10000, (1LL << 30) - 1, &number)
		&& number.integer == 1073741823, "a 30-bit SmallInteger maxVal", 0);
	/* every double's own printString reads back as the double (or is
	 * refused: subnormal) */
	{
		long k;
		for (k = 0; k < 200000; k++) {
			char text[UP_PRINT_FLOAT_MAX + 1];
			double v = randomPositiveDouble();
			size_t len = up_print_float(v, UP_PRINT_ABS, text);
			if (up_parse_number((const unsigned char *)text, 0, len, UP_PARSE_NUMBER, 10000, (1LL << 60) - 1, &number)) {
				check(number.kind == UP_NUMBER_FLOAT && bits(number.real) == bits(v) && number.end == len, "a printString read back", k);
			} else {
				check(bits(v) >> 52 == 0, "only a subnormal printString refused", k);
			}
		}
	}
}


/*** SHA-256 blocks ***/

/* The SHA-256 of msg[0 .. length-1], padded as FIPS 180-4, 5.1.1 pads it
 * (and as Pharo's SHA256>>#processFinalBuffer:bitLength:), its blocks
 * hashed by up_sha256_blocks: in one call, or block by block (one_by_one) */
static void
sha256Of(const unsigned char *msg, size_t length, int one_by_one, unsigned char digest[32])
{
	uint32_t state[8] = {
		0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
	};
	unsigned char tail[128];
	size_t full = length / 64, rest = length % 64, tailBlocks = rest < 56 ? 1 : 2, i;
	uint64_t bitLength = (uint64_t)length * 8;

	if (one_by_one) {
		for (i = 0; i < full; i++) {
			up_sha256_blocks(state, msg + 64 * i, 1);
		}
	} else {
		up_sha256_blocks(state, msg, full);
	}
	memset(tail, 0, sizeof tail);
	if (rest) {
		memcpy(tail, msg + 64 * full, rest);
	}
	tail[rest] = 0x80;
	for (i = 0; i < 8; i++) {
		tail[64 * tailBlocks - 1 - i] = (unsigned char)(bitLength >> (8 * i));
	}
	up_sha256_blocks(state, tail, tailBlocks);
	for (i = 0; i < 32; i++) {
		digest[i] = (unsigned char)(state[i / 4] >> (24 - 8 * (i % 4)));
	}
}

static int
sameHex(const unsigned char digest[32], const char *hex)
{
	char text[65];
	int i;

	for (i = 0; i < 32; i++) {
		snprintf(text + 2 * i, 3, "%02x", digest[i]);
	}
	return strcmp(text, hex) == 0;
}

/* The bytes of the random messages: xorshift64 with its own state, which a
 * few lines of Python make too; SHA256_OF_RANDOM_DIGESTS was computed so,
 * with Python's hashlib */
#define SHA256_OF_RANDOM_DIGESTS "f007b0d5c7ee37873677f080986fd91d11120e645f873909e07b83e53060c053"

static uint64_t shaRng;

static unsigned char
shaByte(void)
{
	shaRng ^= shaRng << 13;
	shaRng ^= shaRng >> 7;
	shaRng ^= shaRng << 17;
	return (unsigned char)(shaRng >> 56);
}

static void
testSHA256(void)
{
	/* FIPS 180-4's examples (NIST's SHA256.pdf) and NIST's additional
	 * vectors of SHA-256 (SHA2_Additional.pdf, but the one of 512 MiB):
	 * repeat times the length bytes of text */
	static const struct { const char *text; size_t length; long repeat; const char *hex; } vectors[] = {
		{ "", 0, 1L, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" },
		{ "abc", 3, 1L, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" },
		{ "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, 1L, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1" },
		{ "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu", 112, 1L, "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1" },
		{ "a", 1, 1000000L, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0" },
		{ "\xbd", 1, 1L, "68325720aabd7c82f30f554b313d0570c95accbb7dc4b5aae11204c08ffe732b" },
		{ "\xc9\x8c\x8eU", 4, 1L, "7abc22c0ae5af26ce93dbb94433a0e0b2e119d014f8e7f65bd56c61ccccd9504" },
		{ "\x00", 1, 55L, "02779466cdec163811d078815c633f21901413081449002f24aa3e80f0b88ef7" },
		{ "\x00", 1, 56L, "d4817aa5497628e7c77e6b606107042bbba3130888c5f47a375e6179be789fbb" },
		{ "\x00", 1, 57L, "65a16cb7861335d5ace3c60718b5052e44660726da4cd13bb745381b235a1785" },
		{ "\x00", 1, 64L, "f5a5fd42d16a20302798ef6ed309979b43003d2320d9f0e8ea9831a92759fb4b" },
		{ "\x00", 1, 1000L, "541b3e9daa09b20bf85fa273e5cbd3e80185aa4ec298e765db87742b70138a53" },
		{ "A", 1, 1000L, "c2e686823489ced2017f6059b8b239318b6364f6dcd835d0a519105a1eadd6e4" },
		{ "U", 1, 1005L, "f4d62ddec0f3dd90ea1380fa16a5ff8dc4c54b21740650f24afc4120903552b0" },
		{ "\x00", 1, 1000000L, "d29751f2649b32ff572b5e0a9f541ea660a50f94ff0beedfb0b692b924cc8025" },
	};
	unsigned char *msg, digest[32], joined[32 * 1101], *copy;
	size_t i, n, length, k;
	long r;

	for (i = 0; i < sizeof vectors / sizeof vectors[0]; i++) {
		size_t unit = vectors[i].length;

		length = unit * (size_t)vectors[i].repeat;
		msg = malloc(length ? length : 1);
		for (r = 0; r < vectors[i].repeat; r++) {
			memcpy(msg + unit * (size_t)r, vectors[i].text, unit);
		}
		sha256Of(msg, length, 0, digest);
		check(sameHex(digest, vectors[i].hex), "a SHA-256 vector of NIST", (long)i);
		sha256Of(msg, length, 1, digest);
		check(sameHex(digest, vectors[i].hex), "a SHA-256 vector of NIST, block by block", (long)i);
		free(msg);
	}
	/* random messages of 0 .. 1100 bytes, each also at an odd address (the
	 * primitive hashes from any index of a ByteArray): the SHA-256 of the 1101
	 * digests, one after the other, is hashlib's */
	shaRng = 0x0123456789ABCDEFULL;
	for (length = 0; length <= 1100; length++) {
		msg = malloc(length + 1);
		for (k = 0; k < length; k++) {
			msg[k] = shaByte();
		}
		sha256Of(msg, length, 0, joined + 32 * length);
		copy = malloc(length + 3);
		memcpy(copy + 3, msg, length);
		sha256Of(copy + 3, length, length % 2, digest);
		check(memcmp(digest, joined + 32 * length, 32) == 0, "a SHA-256 at an odd address", (long)length);
		free(copy);
		free(msg);
	}
	sha256Of(joined, sizeof joined, 0, digest);
	check(sameHex(digest, SHA256_OF_RANDOM_DIGESTS), "the SHA-256 of the digests of the random messages", 0);
	/* blocks hashed in calls of any size give the state of one call */
	shaRng = 42;
	n = 64 * 100;
	msg = malloc(n);
	for (k = 0; k < n; k++) {
		msg[k] = shaByte();
	}
	{
		uint32_t one[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, parts[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
		size_t done = 0, count;

		up_sha256_blocks(one, msg, 100);
		while (done < 100) {
			count = 1 + (size_t)(shaByte() % 7);
			if (count > 100 - done) {
				count = 100 - done;
			}
			up_sha256_blocks(parts, msg + 64 * done, count);
			done += count;
		}
		check(memcmp(one, parts, sizeof one) == 0, "SHA-256 blocks in calls of any size", 0);
		up_sha256_blocks(one, msg, 0);
		check(memcmp(one, parts, sizeof one) == 0, "SHA-256 of no block leaves the state", 0);
	}
	free(msg);
}

int
main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "--vectors") == 0) {
		printVectors();
		printSplitMix64Vectors();
		return 0;
	}
	testKnuth();
	testSplitMix64();
	testSplit();
	testBezier();
	testFma();
	testPrint();
	testSHA256();
	{
		/* --quick (the lane under the sanitizers): a tenth of the random cases */
		long scale = argc > 1 && strcmp(argv[1], "--quick") == 0 ? 10 : 1;

		testFloatDigits(1000000 / scale, 20000000 / scale);
		testParseGrammar();
		testParseValues(2000000 / scale, 300000 / scale);
		printf("floats: %ld against the model of Pharo's method, %ld ties where Ryu rounds to even; "
			"decimals: %ld of %ld random and %ld of %ld near ties answered\n",
			floatChecked, floatTies, answeredRandom, parsedRandom, answeredNear, parsedNear);
	}
	printf("%ld checks, %ld failures\n", checks, failures);
	return failures != 0;
}
