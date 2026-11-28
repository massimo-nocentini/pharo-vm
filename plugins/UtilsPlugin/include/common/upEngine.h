/* upEngine.h -- the engine of the UtilsPlugin: what its primitives compute,
 * without any VM header (src/engine/upEngine.c).  The glue
 * (src/common/UtilsPlugin.c) checks the arguments, reads the objects and
 * makes the results; the image's package VM-Plugins-Primitives (the
 * submodule plugins/UtilsPlugin/vm-plugins-primitives.st) has a Smalltalk
 * twin of every function here, which answers the same bits.
 * docs/UtilsPlugin.md is the contract.
 */

#ifndef UP_ENGINE_H
#define UP_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*** Fused multiply-add ***/

/* x * y + z with one rounding: C99's fma */
double up_fma(double x, double y, double z);


/*** Splitting bytes (primitive_strtok_r) ***/

/* The delimiters as a set of bytes: set[b] is 1 when b is a delimiter */
void up_byte_set(unsigned char set[256], const unsigned char *delimiters, size_t count);

/* An iteration over the pieces of the bytes s[0 .. n-1]:
 *   inclusive = 0: the maximal runs of non-delimiters, in order (no empty
 *                  piece), as strtok_r(3) finds them;
 *   inclusive = 1: the fields between delimiters (every delimiter ends a
 *                  field, so two adjacent delimiters make an empty one),
 *                  but the last field when it is empty: "a\n" has the one
 *                  piece "a", "a\n\n" has "a" and "", "" has none, "\n" has
 *                  "".  With the line ends as delimiters, these are the
 *                  lines of the text.
 * A NUL byte is an ordinary byte. */
typedef struct {
	const unsigned char *s;
	const unsigned char *set;
	size_t n;
	size_t pos;
	int inclusive;
	int done;
} up_splitter;

void up_split_init(up_splitter *it, const unsigned char *s, size_t n, const unsigned char set[256], int inclusive);

/* The next piece, s[*start .. *start + *length - 1]: answers 1, or 0 at
 * the end */
int up_split_next(up_splitter *it, size_t *start, size_t *length);


/*** Bezier curves (primitive_decasteljau) ***/

/* The point at t of the Bezier curve of the n >= 1 control points
 * (xs[k], ys[k]), by the de Casteljau scheme of the UtilsPlugin of
 * pharo-10: Q = P0, then for k = 1 .. n-1
 *     h := h * t(n-k) / (k(1-t) + h * t(n-k)),  Q := (1-h) Q + h Pk
 * with h = 1 at first, each product-sum fused (fma) in this order.  t = 0
 * answers P0, t = 1 answers P(n-1); outside [0, 1] it extrapolates. */
void up_bezier(const double *xs, const double *ys, size_t n, double t, double *qx, double *qy);


/*** Knuth's lagged Fibonacci generator of fractions (primitive_randomknuth_*) ***/

/* ranf_array and ranf_start of Knuth's rng-double.c (TAOCP 3.6), which
 * src/knuth/rng-double.c holds unchanged: the long lag, the quality of the
 * buffer, and the bytes of the two arrays of a generator's state */
#define UP_KNUTH_KK 100
#define UP_KNUTH_QUALITY 1009
#define UP_KNUTH_STATE_BYTES (UP_KNUTH_KK * 8)
#define UP_KNUTH_BUFFER_BYTES (UP_KNUTH_QUALITY * 8)

/* ranf_start(seed) into the state ran_u (only the low 30 bits of seed
 * count, as Knuth's seed & 0x3fffffff) */
void up_knuth_start(int64_t seed, double ran_u[UP_KNUTH_KK]);

/* ranf_arr_cycle: ranf_array(buffer, QUALITY) with the state ran_u, then
 * buffer[KK] = -1, the end of the KK fractions of the cycle (buffer[0 ..
 * KK-1], each in [0, 1)) */
void up_knuth_cycle(double ran_u[UP_KNUTH_KK], double buffer[UP_KNUTH_QUALITY]);

/* Knuth's own check (the main of rng-double.c, without printing): ran_u[0]
 * after ranf_start(310952) and 2009 calls of ranf_array(a, 1009); it is
 * 0.36410514377569680455 */
double up_knuth_selftest(void);


/*** Vigna's SplitMix64 (primitive_splitmix64_*) ***/

/* next() of Sebastiano Vigna's splitmix64.c, which src/vigna/splitmix64.c
 * holds unchanged, on the state *state instead of the file's global x: the
 * state advances by the odd constant UP_SPLITMIX64_GAMMA (modulo 2^64), and
 * the output is a bijective mix of it, so the 2^64 outputs of a period are
 * the 2^64 values of 64 bits, each once */
#define UP_SPLITMIX64_GAMMA 0x9e3779b97f4a7c15ULL

/* Advance *state and answer its next output */
uint64_t up_splitmix64_next(uint64_t *state);

/* The next n outputs of *state, in out[0 .. n-1], *state advanced n times */
void up_splitmix64_fill(uint64_t *state, uint64_t *out, size_t n);

/* The fraction of an output, in [0, 1): its top 53 bits times 2^-53 (exact:
 * every multiple of 2^-53 below 1 is a double) */
double up_splitmix64_fraction(uint64_t output);

/*** Integers to digits (primitive_printinteger) ***/

/* The characters of value in base 2 .. 36, as Pharo's SmallInteger
 * printing writes them (the digits 0-9 then A-Z, a - before a negative
 * value):
 *   UP_PRINT_SPACES  at least length characters: spaces before the sign
 *                    (printOn:base:length:padded: false)
 *   UP_PRINT_ZEROS   at least length characters: zeros after the sign
 *                    (printOn:base:length:padded: true)
 *   UP_PRINT_EXACT   exactly length digits, zeros first, for a value >= 0
 *                    of at most length digits (printStringBase:nDigits:)
 * up_print_integer_size answers how many characters that is, or 0 when the
 * base is not in 2 .. 36, the mode is none of these, or UP_PRINT_EXACT does
 * not apply; up_print_integer writes them into out[0 .. size-1], which must
 * hold them, and answers the size (or 0, writing nothing) */
#define UP_PRINT_SPACES 0
#define UP_PRINT_ZEROS 1
#define UP_PRINT_EXACT 2

size_t up_print_integer_size(int64_t value, unsigned base, size_t length, int mode);
size_t up_print_integer(int64_t value, unsigned base, size_t length, int mode, char *out);

/*** Floats to digits (primitive_printfloat) ***/

/* The shortest digits of a finite double v > 0, chosen as Pharo's
 * Float>>absPrintExactlyOn:base: chooses them for base 10 (Burger and
 * Dybvig's free format: the fewest digits that read back as v, the bounds
 * of v's interval included when its significand is even, the nearer of two
 * candidates, and a tie rounded up): *digits holds them (no leading or
 * trailing zero), and v is about 0.<digits> * 10^*exponent.  Answers their
 * number (1 .. 17), or 0 when v is not finite or not > 0 (adapted Ryu,
 * src/engine/upRyu.c) */
int up_float_digits(double v, uint64_t *digits, int *exponent);

/* The characters of v as Pharo prints it in base 10:
 *   UP_PRINT_ABS     as Float>>absPrintExactlyOn:base: 10, for a finite v > 0
 *                    (fixed notation for exponents -3 .. 6, '0.001',
 *                    '123.0', else '1.5e-7', '1.0e100')
 *   UP_PRINT_SIGNED  as Float>>printOn:base: 10 with the exact policy, for a
 *                    finite v: a - first when the sign bit is set, '0.0' and
 *                    '-0.0' for the zeros
 * into out[0 .. UP_PRINT_FLOAT_MAX - 1]; answers how many characters, or 0
 * (writing nothing) for any other v or mode.  Infinities and NaNs are
 * never printed here: Pharo's code prints them */
#define UP_PRINT_ABS 0
#define UP_PRINT_SIGNED 1
#define UP_PRINT_FLOAT_MAX 32

size_t up_print_float(double v, int mode, char *out);

/*** Decimal numbers to Integers and Floats (primitive_parsenumber) ***/

/* The number at s[start .. limit-1] as Pharo's NumberParser reads it, when
 * it is one of the forms below and its value is certain; else nothing.
 *   UP_PARSE_NUMBER   as NumberParser>>nextNumber (Number readFrom:,
 *                     String>>asNumber, the compiler's literals):
 *                       [-]digits                     an Integer
 *                       [-]digits e|d|q digits        an Integer (exponent >= 0)
 *                       [-]digits.digits [e|d|q [-]digits]  a Float
 *                     and the forms that stop before a '.' that no digit
 *                     follows, an exponent letter that no digit follows
 *                     ('12.e5' is 12, '1.5e+5' is 1.5);
 *   UP_PARSE_INTEGER  as NumberParser>>nextIntegerBase: 10 (Integer
 *                     readFrom:): [-]digits.
 * Nothing (0) for: no digit; a radix ('16r'); a '_' next to the number
 * (Pharo 13 to 15 read separators, 12 does not); a scale ('s'); a negative
 * exponent without a fraction; an exponent above max_exponent (Pharo raises
 * an error); an Integer beyond up_parse_integer_max; a Float that would be
 * subnormal, infinite or zero from non-zero digits; and the rare decimals
 * whose nearest double the 128-bit products do not settle (a tie, or one
 * too close to one).  Otherwise answers 1 and sets *result: the kind, the
 * value (Floats correctly rounded, -0.0 for a negative zero) and end, the
 * index after the last character that NumberParser consumes. */
#define UP_PARSE_NUMBER 0
#define UP_PARSE_INTEGER 1

#define UP_NUMBER_INTEGER 1
#define UP_NUMBER_FLOAT 2

typedef struct {
	int kind;			/* UP_NUMBER_INTEGER or UP_NUMBER_FLOAT */
	int64_t integer;
	double real;
	size_t end;
} up_number;

int up_parse_number(const unsigned char *s, size_t start, size_t limit, int mode,
	int64_t max_exponent, int64_t integer_max, up_number *result);

/* The nearest double to w * 10^q (ties to even), when the 128-bit products
 * settle it and it is a normal double: answers 1 and sets *out, else 0.
 * truncated: the decimal is more than w (digits were dropped), and less
 * than w + 1 */
int up_decimal_to_double(uint64_t w, int64_t q, int truncated, double *out);

/*** SHA-256 blocks (primitive_sha256) ***/

/* The compression function of SHA-256 (FIPS 180-4, 6.2.2) on blocks blocks
 * of 64 bytes at bytes, in order: state holds the hash values H0 .. H7 and
 * is updated by each block.  The words of a block are read big-endian, on
 * any machine.  No padding: the image pads the last block (Pharo's
 * SHA256>>#processFinalBuffer:bitLength:) */
void up_sha256_blocks(uint32_t state[8], const unsigned char *bytes, size_t blocks);

#ifdef __cplusplus
}
#endif

#endif /* UP_ENGINE_H */
