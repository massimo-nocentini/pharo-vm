/* enginetest.c -- tests of the PCRE2Plugin's engine (src/engine) through
 * pcEngine.h, as tests/run-c-tests.sh builds them (lanes engine, engine-gcc,
 * engine-uchar, engine-asan, engine-nojit, engine-jitrefused, engine-wasm),
 * with -DPC_TESTING.  PCRE2's own pcre2.h (width 0) is included for the
 * option constants and the reference loops only.
 *
 *   enginetest --expect-jit N [--measure-stack]
 *
 * Parts: info, compile options and errors, names, limits (nesting, length,
 * JIT status), the windowable flag, a compile corpus, handles, budgets,
 * messages, UTF-8 helpers, scanning (cases against a reference loop that
 * calls PCRE2 directly and passes the image's options to every match,
 * resumption at every buffer size, widening, header and misuse, time
 * slices, UTF-8/UTF-32 checks and the validated flag, limits, the JIT
 * stack retry and the interpreter fallback), windows (SPEC 3.6.1 with the
 * JIT only, section 10: windowed == unwindowed for 48 patterns and W 1, 2,
 * 3, 64 and adaptive, window edges, the per-window budget's bound, the
 * ReDoS searches, the strict context's worst call for wasm lane 87),
 * substitution (cases against pcre2_substitute itself, OVERFLOW at every
 * destination size, windows, slices, state checks, widening, the JIT
 * stack fallback), the compile stack.
 *
 * N is the JIT state the lane must see (0 works, 1 no executable memory,
 * 2 not built).  --measure-stack measures the C stack of compiling and
 * JIT-compiling patterns nested to the parentheses cap (not under ASan,
 * whose frames differ) and fails when it exceeds half the compile stack
 * guard (SPEC 3.7).
 *
 * The last lines printed are "answers <digest>" lines: a digest of every
 * answer that must not depend on the JIT (statuses, offsets, info words
 * other than the JIT ones); run-c-tests.sh compares them between lanes.
 */

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
# define _POSIX_C_SOURCE 200809L	/* pthread_attr_setstack */
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PCRE2_CODE_UNIT_WIDTH 0
#ifndef PCRE2_STATIC
# define PCRE2_STATIC
#endif
#include "pcre2.h"
#include "pcEngine.h"

#ifdef __EMSCRIPTEN__
# include <emscripten/stack.h>
# define WASM 1
#else
# include <pthread.h>
# define WASM 0
#endif

#if defined(__has_feature)
# if __has_feature(address_sanitizer)
#  define ASAN 1
# endif
#endif
#if !defined(ASAN) && defined(__SANITIZE_ADDRESS__)
# define ASAN 1
#endif
#ifndef ASAN
# define ASAN 0
#endif

static int failures, checks;
static int expectJit = -1;

static void
check(int ok, const char *format, ...)
{
	va_list args;

	checks++;
	if (ok) {
		return;
	}
	failures++;
	printf("FAILED: ");
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
	fflush(stdout);
}

static void *
xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);

	if (p == NULL) {
		printf("out of memory\n");
		exit(2);
	}
	return p;
}


/*** Answers digest (FNV-1a 64) ***/

typedef struct {
	const char *name;
	uint64_t h;
	uint64_t n;
} Digest;

static void
dput(Digest *d, int64_t v)
{
	unsigned char b[8];
	int i;

	memcpy(b, &v, sizeof b);
	if (d->h == 0) {
		d->h = UINT64_C(0xcbf29ce484222325);
	}
	for (i = 0; i < 8; i++) {
		d->h ^= b[i];
		d->h *= UINT64_C(0x100000001b3);
	}
	d->n++;
}


/*** Texts ***/

static pc_text
bytes(const char *s)
{
	pc_text t;

	t.units = s;
	t.length = strlen(s);
	t.wide = 0;
	t.isByteArray = 0;
	t.readOnly = 0;
	return t;
}

static pc_text
bytesN(const void *s, size_t n, int isByteArray)
{
	pc_text t;

	t.units = s;
	t.length = n;
	t.wide = 0;
	t.isByteArray = isByteArray;
	t.readOnly = 0;
	return t;
}

/* a WideString of the bytes of s (Latin-1), in a buffer of the caller */
static pc_text
wideOf(const char *s, uint32_t *w)
{
	pc_text t;
	size_t i, n = strlen(s);

	for (i = 0; i < n; i++) {
		w[i] = (unsigned char)s[i];
	}
	t.units = w;
	t.length = n;
	t.wide = 1;
	t.isByteArray = 0;
	t.readOnly = 0;
	return t;
}

static pc_text
wideN(const uint32_t *w, size_t n)
{
	pc_text t;

	t.units = w;
	t.length = n;
	t.wide = 1;
	t.isByteArray = 0;
	t.readOnly = 0;
	return t;
}

static uint32_t ctxDefault[8];

/* compile with the default context words but JIT (ctx[5] = jit) */
static int64_t
comp(const pc_text *p, int mode, uint32_t options, int jit, uint32_t info[16])
{
	uint32_t ctx[8];

	memcpy(ctx, ctxDefault, sizeof ctx);
	ctx[5] = (uint32_t)jit;
	return pc_compile(p, mode, options, ctx, info);
}

/* the JIT status (compile's info[6]) of a code that wants JIT code, by the
   lane's JIT state (3: disabled by pc_test_force_jit_state) */
static uint32_t
wantJitStatus(void)
{
	return expectJit == 0 ? 0 : expectJit == 1 ? 3 : expectJit == 2 ? 2 : 1;
}

static int
isHandle(int64_t h)
{
	return h >= (INT64_C(1) << 56) && h < (INT64_C(1) << 57);
}

/* the stats slot i */
static uint64_t
statSlot(int i)
{
	uint64_t s[PC_STAT_SLOTS];

	pc_stats(s);
	return s[i];
}


/*** Info ***/

static void
testInfo(void)
{
	pc_info_t info;

	pc_info(&info);
	check(info.protocol == 1, "info: protocol %u", info.protocol);
	check(strcmp(info.pluginVersion, "PCRE2Plugin 1.0") == 0, "info: plugin version %s", info.pluginVersion);
	check(strcmp(info.pcre2Version, "10.49") == 0, "info: PCRE2 version %s", info.pcre2Version);
	check(strcmp(info.platform, WASM ? "emscripten" : "native") == 0, "info: platform %s", info.platform);
	check(expectJit < 0 || info.jitState == (uint32_t)expectJit, "info: JIT state %u, expected %d",
	      info.jitState, expectJit);
	check((info.jitState == PC_JIT_NOT_BUILT) == (info.jitTarget[0] == 0), "info: JIT target '%s' with state %u",
	      info.jitTarget, info.jitState);
	check(strcmp(info.unicodeVersion, "17.0.0") == 0, "info: Unicode %s", info.unicodeVersion);
	check(info.linkSize == 4, "info: LINK_SIZE %u", info.linkSize);
	check(info.matchLimit == 10000000 && info.depthLimit == 10000000, "info: limits");
	check(info.heapLimitKiB == (WASM ? 16384u : 262144u), "info: heap limit %llu", (unsigned long long)info.heapLimitKiB);
	check(info.timeSliceMs == (WASM ? 20u : 50u), "info: time slice");
	check(info.jitStackMaxKiB == (info.jitState == PC_JIT_NOT_BUILT ? 0u : 8192u), "info: JIT stack max");
	check(info.maxPatternLength == (WASM ? 262144u : 1048576u), "info: max pattern length");
	check(info.compiledBudget == (WASM ? 32u << 20 : 512u << 20), "info: compiled budget");
	check(info.transientBudget == (WASM ? UINT64_C(64) << 20 : UINT64_C(1) << 30), "info: transient budget");
	check(info.maxHandles == 1u << 20, "info: max handles");
	check(info.parensCap == (WASM ? 250u : 300u), "info: parens cap %llu", (unsigned long long)info.parensCap);
	check(info.stackGuardKiB == (WASM ? 144u : 512u), "info: stack guard");
	printf("-- info: JIT state %u, target '%s'\n", info.jitState, info.jitTarget);
}


/*** Compile ***/

static const uint32_t compileAllowed[] = {
	PCRE2_ALLOW_EMPTY_CLASS, PCRE2_ALT_BSUX, PCRE2_CASELESS, PCRE2_DOLLAR_ENDONLY, PCRE2_DOTALL,
	PCRE2_DUPNAMES, PCRE2_EXTENDED, PCRE2_FIRSTLINE, PCRE2_MATCH_UNSET_BACKREF, PCRE2_MULTILINE,
	PCRE2_NEVER_UCP, PCRE2_NO_AUTO_CAPTURE, PCRE2_NO_AUTO_POSSESS, PCRE2_NO_DOTSTAR_ANCHOR,
	PCRE2_NO_START_OPTIMIZE, PCRE2_UCP, PCRE2_UNGREEDY, PCRE2_ALT_CIRCUMFLEX, PCRE2_ALT_VERBNAMES,
	PCRE2_EXTENDED_MORE, PCRE2_LITERAL, PCRE2_ALT_EXTENDED_CLASS, PCRE2_ENDANCHORED, PCRE2_ANCHORED,
	PCRE2_AUTO_CALLOUT
};

static const uint32_t extraAllowed[] = {
	PCRE2_EXTRA_BAD_ESCAPE_IS_LITERAL, PCRE2_EXTRA_MATCH_WORD, PCRE2_EXTRA_MATCH_LINE,
	PCRE2_EXTRA_ESCAPED_CR_IS_LF, PCRE2_EXTRA_ALT_BSUX, PCRE2_EXTRA_CASELESS_RESTRICT, PCRE2_EXTRA_ASCII_BSD,
	PCRE2_EXTRA_ASCII_BSS, PCRE2_EXTRA_ASCII_BSW, PCRE2_EXTRA_ASCII_POSIX, PCRE2_EXTRA_ASCII_DIGIT,
	PCRE2_EXTRA_PYTHON_OCTAL, PCRE2_EXTRA_NO_BS0, PCRE2_EXTRA_NEVER_CALLOUT, PCRE2_EXTRA_TURKISH_CASING
};

static void
testOptions(Digest *d)
{
	uint32_t info[16], ctx[8], allowed = 0, bit;
	pc_text a = bytes("a");
	int64_t h;
	size_t i;
	int mode;

	for (i = 0; i < sizeof compileAllowed / sizeof compileAllowed[0]; i++) {
		allowed |= compileAllowed[i];
	}
	for (mode = 0; mode < 4; mode++) {
		int utf = mode == 1 || mode == 3;

		for (i = 0; i < sizeof compileAllowed / sizeof compileAllowed[0]; i++) {
			h = comp(&a, mode, compileAllowed[i], 1, info);
			check(isHandle(h), "options: mode %d option %#x answers %lld", mode, compileAllowed[i], (long long)h);
			check(!isHandle(h) || (info[4] & compileAllowed[i]) || compileAllowed[i] == PCRE2_LITERAL
			      || compileAllowed[i] == PCRE2_NO_START_OPTIMIZE || compileAllowed[i] == PCRE2_NO_DOTSTAR_ANCHOR,
			      "options: mode %d option %#x not in ALLOPTIONS %#x", mode, compileAllowed[i], info[4]);
			check(!isHandle(h) || ((info[4] & PCRE2_UTF) != 0) == utf, "options: mode %d UTF %#x", mode, info[4]);
			check(!isHandle(h) || (info[4] & PCRE2_USE_OFFSET_LIMIT), "options: USE_OFFSET_LIMIT %#x", info[4]);
			check(!isHandle(h) || compileAllowed[i] == PCRE2_LITERAL
			      || ((info[4] & PCRE2_NEVER_BACKSLASH_C) && (utf || (info[4] & PCRE2_NEVER_UTF))),
			      "options: NEVER_BACKSLASH_C and NEVER_UTF %#x", info[4]);
			dput(d, h > 0 ? 1 : h);
			dput(d, info[4]);
			pc_free(h);
		}
		h = comp(&a, mode, PCRE2_MATCH_INVALID_UTF, 1, info);
		check(utf ? isHandle(h) : h == PC_E_OPTION, "options: MATCH_INVALID_UTF in mode %d: %lld", mode, (long long)h);
		pc_free(h);
		for (bit = 1; bit != 0; bit <<= 1) {
			if (allowed & bit || bit == PCRE2_MATCH_INVALID_UTF) {
				continue;
			}
			h = comp(&a, mode, bit, 1, info);
			check(h == PC_E_OPTION, "options: refused bit %#x in mode %d answers %lld", bit, mode, (long long)h);
		}
		for (i = 0; i < sizeof extraAllowed / sizeof extraAllowed[0]; i++) {
			memcpy(ctx, ctxDefault, sizeof ctx);
			ctx[4] = extraAllowed[i];
			/* TURKISH_CASING needs UCP (or UTF): PCRE2's error 204 otherwise */
			h = pc_compile(&a, mode, extraAllowed[i] == PCRE2_EXTRA_TURKISH_CASING ? PCRE2_UCP : 0, ctx, info);
			/* ... and UTF in the 8-bit library: error 205 in mode 0 */
			check(mode == 0 && extraAllowed[i] == PCRE2_EXTRA_TURKISH_CASING ? h == 205
			      : isHandle(h) && info[5] == extraAllowed[i], "options: extra %#x in mode %d: %lld, %#x",
			      extraAllowed[i], mode, (long long)h, info[5]);
			pc_free(h);
		}
		memcpy(ctx, ctxDefault, sizeof ctx);
		ctx[4] = PCRE2_EXTRA_ALLOW_SURROGATE_ESCAPES;
		h = pc_compile(&a, mode, 0, ctx, info);
		check(utf ? isHandle(h) : h == PC_E_OPTION, "options: ALLOW_SURROGATE_ESCAPES in mode %d: %lld", mode,
		      (long long)h);
		pc_free(h);
		ctx[4] = PCRE2_EXTRA_ALLOW_LOOKAROUND_BSK;
		check(pc_compile(&a, mode, 0, ctx, info) == PC_E_OPTION, "options: ALLOW_LOOKAROUND_BSK refused");
		ctx[4] = 1u << 20;
		check(pc_compile(&a, mode, 0, ctx, info) == PC_E_OPTION, "options: an unknown extra bit refused");
		/* the other context words */
		{
			static const struct { int word; uint32_t value; int ok; } words[] = {
				{ 0, 1, 1 }, { 0, 6, 1 }, { 0, 7, 0 }, { 1, 1, 1 }, { 1, 2, 1 }, { 1, 3, 0 },
				{ 2, 1, 1 }, { 2, 0xFFFFFFFFu, 1 }, { 3, 1, 1 }, { 3, 0xFFFFFFFFu, 1 },
				{ 5, 0, 1 }, { 5, 1, 1 }, { 5, 2, 0 }, { 6, 1, 0 }, { 7, 1, 0 }
			};
			size_t k;

			for (k = 0; k < sizeof words / sizeof words[0]; k++) {
				memcpy(ctx, ctxDefault, sizeof ctx);
				ctx[words[k].word] = words[k].value;
				h = pc_compile(&a, mode, 0, ctx, info);
				check(words[k].ok ? isHandle(h) : h == PC_E_OPTION, "options: context [%d] = %u in mode %d: %lld",
				      words[k].word, words[k].value, mode, (long long)h);
				pc_free(h);
			}
		}
		check(pc_compile(&a, mode, 0, ctxDefault, info) > 0, "options: the default context");
	}
	check(pc_compile(&a, 4, 0, ctxDefault, info) == PC_E_OPTION, "options: mode 4");
	check(pc_compile(&a, -1, 0, ctxDefault, info) == PC_E_OPTION, "options: mode -1");
	pc_free_all();
}

/* the compile errors and conversions of SPEC 5.1 */
static void
testCompileErrors(Digest *d)
{
	uint32_t info[16], w[64];
	pc_text p;
	int64_t h;
	int mode;

	for (mode = 0; mode < 4; mode++) {
		int utf = mode == 1 || mode == 3;

		p = bytes("(*UTF)a");
		h = comp(&p, mode, 0, 1, info);
		check(utf ? isHandle(h) : h == 174, "errors: (*UTF) in mode %d answers %lld", mode, (long long)h);
		pc_free(h);
		p = bytes("a\\Cb");
		h = comp(&p, mode, 0, 1, info);
		check(h == 183 && info[0] == 3, "errors: \\C in mode %d answers %lld at %u", mode, (long long)h, info[0]);
		p = bytes("a(b");
		h = comp(&p, mode, 0, 1, info);
		check(h == 114 && info[0] == 3, "errors: a(b in mode %d answers %lld at %u", mode, (long long)h, info[0]);
		dput(d, h);
		dput(d, info[0]);
		p = wideOf("a(b", w);
		h = comp(&p, mode, 0, 1, info);
		check(h == 114 && info[0] == 3, "errors: wide a(b in mode %d answers %lld at %u", mode, (long long)h,
		      info[0]);
	}
	/* error offsets in characters for a pattern the plugin encoded to UTF-8 */
	{
		uint32_t lam[] = { 0x3BB, 0x3BB, 'a', '(', 'b' };

		p = wideN(lam, 5);
		h = comp(&p, 1, 0, 1, info);
		check(h == 114 && info[0] == 5, "errors: encoded offset %lld at %u (5 characters)", (long long)h, info[0]);
		p = bytes("\xE9\xE9" "a(b");	/* Latin-1, encoded to 4 + 3 bytes */
		h = comp(&p, 1, 0, 1, info);
		check(h == 114 && info[0] == 5, "errors: Latin-1 encoded offset %lld at %u", (long long)h, info[0]);
		p = bytesN("\xCE\xBB" "a(b", 5, 1);	/* a ByteArray: offsets stay bytes */
		h = comp(&p, 1, 0, 1, info);
		check(h == 114 && info[0] == 5, "errors: ByteArray offset %lld at %u", (long long)h, info[0]);
	}
	/* not representable */
	{
		uint32_t lam[] = { 'x', 'y', 0x3BB, 'z' };
		uint32_t sur[] = { 'x', 0xD800 };
		uint32_t big[] = { 0x110000 };

		p = wideN(lam, 4);
		h = comp(&p, 0, 0, 1, info);
		check(h == PC_NOT_REPRESENTABLE && info[0] == 2, "errors: lambda in mode 0: %lld at %u", (long long)h,
		      info[0]);
		h = comp(&p, 1, 0, 1, info);
		check(isHandle(h) && (info[15] & PC_INFO_CONVERTED), "errors: lambda in mode 1: %lld", (long long)h);
		pc_free(h);
		h = comp(&p, 2, 0, 1, info);
		check(isHandle(h) && !(info[15] & PC_INFO_CONVERTED), "errors: lambda in mode 2: %lld", (long long)h);
		pc_free(h);
		p = wideN(sur, 2);
		h = comp(&p, 1, 0, 1, info);
		check(h == PC_NOT_REPRESENTABLE && info[0] == 1, "errors: surrogate in mode 1: %lld at %u", (long long)h,
		      info[0]);
		p = wideN(big, 1);
		h = comp(&p, 1, 0, 1, info);
		check(h == PC_NOT_REPRESENTABLE && info[0] == 0, "errors: 0x110000 in mode 1: %lld", (long long)h);
		h = comp(&p, 2, 0, 1, info);
		check(isHandle(h), "errors: 0x110000 in mode 2: %lld", (long long)h);
		pc_free(h);
		/* an invalid UTF pattern: PCRE2's (negative) UTF error code, as pcre2_match's */
		h = comp(&p, 3, 0, 1, info);
		check(h == PCRE2_ERROR_UTF32_ERR2 && info[0] == 0, "errors: 0x110000 in mode 3 answers %lld", (long long)h);
		dput(d, h);
		p = bytes("\xE9t\xE9");
		h = comp(&p, 0, PCRE2_CASELESS, 1, info);
		check(isHandle(h) && !(info[15] & PC_INFO_CONVERTED), "errors: Latin-1 bytes in mode 0: %lld", (long long)h);
		pc_free(h);
		h = comp(&p, 2, 0, 1, info);
		check(isHandle(h) && (info[15] & PC_INFO_CONVERTED), "errors: bytes widened in mode 2: %lld", (long long)h);
		pc_free(h);
		p = bytesN("\xE9", 1, 1);	/* a ByteArray that is not UTF-8 */
		h = comp(&p, 1, 0, 1, info);
		check(h == PCRE2_ERROR_UTF8_ERR2 && info[0] == 0, "errors: invalid UTF-8 pattern answers %lld at %u",
		      (long long)h, info[0]);
		dput(d, h);
	}
	/* the empty pattern */
	p = bytesN(NULL, 0, 0);
	h = comp(&p, 0, 0, 1, info);
	check(isHandle(h) && info[12] == 1, "errors: the empty pattern: %lld", (long long)h);
	pc_free(h);
	pc_free_all();
}

static void
testNames(Digest *d)
{
	static const char pattern[] = "(?<y>\\d{4})-(?<m>\\d\\d)|(?<y>x)";
	static const uint8_t want8[] = { 0, 2, 'm', 0, 0, 1, 'y', 0, 0, 3, 'y', 0 };
	static const uint32_t want32[] = { 2, 'm', 0, 1, 'y', 0, 3, 'y', 0 };
	uint32_t info[16], w[64];
	uint8_t table[64];
	pc_text p = bytes(pattern);
	size_t written;
	int64_t h;
	int width, mode;
	uint32_t pairs;

	h = comp(&p, 0, PCRE2_DUPNAMES, 1, info);
	check(isHandle(h) && info[1] == 3 && info[2] == 3 && info[3] == 4, "names: 8-bit %lld %u %u %u", (long long)h,
	      info[1], info[2], info[3]);
	check(pc_name_table(h, table, sizeof table, &written) == 0 && written == sizeof want8
	      && memcmp(table, want8, sizeof want8) == 0, "names: the 8-bit table (%zu bytes)", written);
	check(pc_name_table(h, table, 11, &written) == PC_E_BUFFER && written == 12, "names: a small buffer");
	check(pc_handle_info(h, &width, &mode, &pairs) == 0 && width == 8 && mode == 0 && pairs == 4,
	      "names: handle info");
	pc_free(h);
	p = wideOf(pattern, w);
	h = comp(&p, 2, PCRE2_DUPNAMES, 1, info);
	check(isHandle(h) && info[2] == 3 && info[3] == 3, "names: 32-bit %lld %u %u", (long long)h, info[2], info[3]);
	check(pc_name_table(h, table, sizeof table, &written) == 0 && written == sizeof want32
	      && memcmp(table, want32, sizeof want32) == 0, "names: the 32-bit table (%zu bytes)", written);
	check(pc_handle_info(h, &width, &mode, &pairs) == 0 && width == 32 && mode == 2 && pairs == 4,
	      "names: 32-bit handle info");
	dput(d, (int64_t)written);
	pc_free(h);
	p = bytes("a(b)");
	h = comp(&p, 0, 0, 1, info);
	check(pc_name_table(h, table, 0, &written) == 0 && written == 0, "names: no names");
	pc_free(h);
	check(pc_name_table(h, table, sizeof table, &written) == PC_E_NOTFOUND, "names: a freed handle");
}

/* a pattern of n nested groups: open n times, then "a", then ")" n times */
static char *
nested(const char *open, size_t n)
{
	size_t k = strlen(open), i;
	char *s = xmalloc(n * (k + 1) + 2), *p = s;

	for (i = 0; i < n; i++) {
		memcpy(p, open, k);
		p += k;
	}
	*p++ = 'a';
	for (i = 0; i < n; i++) {
		*p++ = ')';
	}
	*p = 0;
	return s;
}

static void
testLimits(Digest *d)
{
	uint32_t info[16], ctx[8];
	pc_info_t pi;
	char *s;
	pc_text p;
	int64_t h;
	size_t i;

	pc_info(&pi);
	/* 5000 alternatives: more than 64 K units of compiled code, which needs LINK_SIZE 4 */
	s = xmalloc(5000 * 16);
	s[0] = 0;
	for (i = 0; i < 5000; i++) {
		sprintf(s + strlen(s), "%sw%05zuabcdefgh", i ? "|" : "", i);
	}
	p = bytes(s);
	h = comp(&p, 0, 0, 1, info);
	check(isHandle(h) && info[9] > 65536, "limits: 5000 alternatives: %lld, %u bytes", (long long)h, info[9]);
	dput(d, h > 0 ? 1 : h);
	pc_free(h);
	free(s);
	/* 300 nested groups: PCRE2's default limit 250 */
	s = nested("(", 300);
	p = bytes(s);
	h = comp(&p, 0, 0, 1, info);
	check(h == 119, "limits: 300 nested groups answer %lld", (long long)h);
	dput(d, h);
	memcpy(ctx, ctxDefault, sizeof ctx);
	ctx[3] = 300;
	h = pc_compile(&p, 0, 0, ctx, info);
	check(isHandle(h) || (WASM && h == 119), "limits: 300 nested groups with limit 300 answer %lld", (long long)h);
	pc_free(h);
	free(s);
	/* nested to the cap: compiles; one more: 119 */
	s = nested("(", (size_t)pi.parensCap);
	p = bytes(s);
	memcpy(ctx, ctxDefault, sizeof ctx);
	ctx[3] = 0xFFFFFFFFu;
	h = pc_compile(&p, 0, 0, ctx, info);
	check(isHandle(h) || (ASAN && h == 133), "limits: %llu nested groups (the cap) answer %lld",
	      (unsigned long long)pi.parensCap, (long long)h);
	pc_free(h);
	free(s);
	s = nested("(", (size_t)pi.parensCap + 1);
	p = bytes(s);
	h = pc_compile(&p, 0, 0, ctx, info);
	check(h == 119, "limits: cap + 1 nested groups answer %lld", (long long)h);
	free(s);
	/* 100,000 nested groups with the limit at 2^31 - 1: clamped (119; PCRE2
	   checks the nesting while parsing); with the cap lifted, 60,000 atomic
	   groups (capturing groups stop at 65535, error 197; PCRE2 counts the
	   nesting in 16 bits, 100,000 gives error 122; 180,001 units fit the
	   wasm maximum pattern length) stop at the compile stack guard (133),
	   never a crash (on wasm: before V8's own stack overflows) */
	s = nested("(", 100000);
	p = bytes(s);
	ctx[3] = 0x7FFFFFFFu;
	h = pc_compile(&p, 0, 0, ctx, info);
	check(h == 119, "limits: 100,000 nested groups clamped answer %lld", (long long)h);
	free(s);
	s = nested("(?>", 60000);
	p = bytes(s);
	pc_test_set_parens_cap(0xFFFFFFFFu);
	h = pc_compile(&p, 0, 0, ctx, info);
	check(h == 133, "limits: 60,000 nested groups without the cap answer %lld (want 133, the stack guard)",
	      (long long)h);
	h = pc_compile(&p, 2, 0, ctx, info);
	check(h == 133, "limits: 60,000 nested groups (32-bit) without the cap answer %lld", (long long)h);
	pc_test_set_parens_cap(0);
	free(s);
	/* the maximum pattern length */
	memcpy(ctx, ctxDefault, sizeof ctx);
	ctx[2] = 3;
	p = bytes("abcd");
	h = pc_compile(&p, 0, 0, ctx, info);
	check(h == 188, "limits: a pattern longer than its maximum answers %lld", (long long)h);
	dput(d, h);
	/* JIT status (SPEC 3.9.3 [6]) */
	p = bytes("(*NO_JIT)a");
	h = comp(&p, 0, 0, 1, info);
	check(isHandle(h) && info[6] == (expectJit == 2 ? 2u : 1u) && info[8] == 0, "limits: (*NO_JIT): JIT status %u",
	      info[6]);
	pc_free(h);
	p = bytes("a+b");
	h = comp(&p, 0, 0, 1, info);
	check(isHandle(h) && info[6] == wantJitStatus(), "limits: JIT status %u, expected %u (rc %d, size %u)", info[6],
	      wantJitStatus(), (int)info[7], info[8]);
	check((info[8] > 0) == (wantJitStatus() == 0), "limits: JIT size %u", info[8]);
	check(!(info[15] & PC_INFO_WINDOWABLE) == (wantJitStatus() != 0), "limits: windowable flag %#x", info[15]);
	pc_free(h);
	h = comp(&p, 0, 0, 0, info);
	check(isHandle(h) && info[6] == (expectJit == 2 ? 2u : 1u), "limits: JIT not requested: %u", info[6]);
	pc_free(h);
	pc_free_all();
}

/* every pattern of the windowable rule (SPEC section 10) */
static void
testWindowable(Digest *d)
{
	static const struct { const char *pattern; uint32_t options; int windowable; } cases[] = {
		{ "\\d+", 0, 1 }, { "a|b", 0, 1 }, { "(?<=x)y", 0, 1 }, { "\\bword\\b", 0, 1 },
		{ "^a", 0, 0 }, { "^a", PCRE2_MULTILINE, 1 }, { "\\Aa", 0, 0 }, { "a", PCRE2_ANCHORED, 0 },
		{ "a", PCRE2_FIRSTLINE, 0 }, { ".*x", PCRE2_DOTALL, 0 }, { "\\Gx", 0, 0 }, { "a(*COMMIT)b", 0, 0 },
		{ "a(*SKIP)b", 0, 0 }, { "(*NOTEMPTY_ATSTART)a*", 0, 0 }, { "a(*PRUNE)b", 0, 1 }, { "x$", 0, 1 }
	};
	uint32_t info[16];
	size_t i;

	for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		pc_text p = bytes(cases[i].pattern);
		int64_t h = comp(&p, 0, cases[i].options, 1, info);
		int want = cases[i].windowable && expectJit == 0;

		check(isHandle(h) && ((info[15] & PC_INFO_WINDOWABLE) != 0) == want, "windowable: %s (%#x): %#x, want %d",
		      cases[i].pattern, cases[i].options, info[15], want);
		dput(d, info[4]);
		pc_free(h);
	}
}

/* a corpus of patterns in every mode: the answers, for the digest */
static void
testCorpus(Digest *d)
{
	static const char *const patterns[] = {
		"\\w+", "(\\d+)-(?<m>\\d+)", "[[:alpha:]]+", "(?i)\xC9t\xE9", "\\p{Lu}", "a{2,5}?", "(a|b)*c", "\\s",
		"(?=x)\\w", "(?<=ab)c", "(?x) a b # c", "\\x{100}", "[\\x{80}-\\x{10FFFF}]", "\\N{U+41}", "(?<n>a)\\k<n>",
		"\\R", "\\X", "a++b", "(?>a+)b", "(?|(a)|(b))", "\\Qa.b\\E", "[\\d-z]", "x{1000}", "(*LIMIT_MATCH=10)a",
		"(?C1)a", "(*CR)a$", "\\o{777}", "[]", "(?", "*a", "a{3,2}", "\\", "[z-a]", "(?<1a>x)", ""
	};
	uint32_t info[16], w[256];
	size_t i;
	int mode, k;

	for (i = 0; i < sizeof patterns / sizeof patterns[0]; i++) {
		for (mode = 0; mode < 4; mode++) {
			for (k = 0; k < 2; k++) {
				pc_text p = k == 0 ? bytes(patterns[i]) : wideOf(patterns[i], w);
				int64_t h = comp(&p, mode, PCRE2_UCP, 1, info);
				int j;

				dput(d, isHandle(h) ? 1 : h);
				for (j = 0; j < 16; j++) {
					if (j < 6 || j > 8) {
						dput(d, j == 15 ? (int64_t)(info[j] & ~(uint32_t)PC_INFO_WINDOWABLE) : (int64_t)info[j]);
					}
				}
				pc_free(h);
			}
		}
	}
}


/*** Handles ***/

static int64_t
compileA(void)
{
	uint32_t info[16];
	pc_text p = bytes("a");

	return comp(&p, 0, 0, 1, info);
}

static uint32_t
indexOf(int64_t h)
{
	return (uint32_t)((uint64_t)h & 0xFFFFF);
}

static uint32_t
generationOf(int64_t h)
{
	return (uint32_t)(((uint64_t)h >> 20) & 0xFFFFF);
}

static uint32_t
nonceOf(int64_t h)
{
	return (uint32_t)(((uint64_t)h >> 40) & 0xFFFF);
}

static void
testHandles(void)
{
	int64_t a, b, c, forged, *many;
	int width, mode, i;
	uint32_t pairs, nonce;
	size_t live0;

	/* a fresh table */
	pc_shutdown();
	pc_init(UINT64_C(0x1234567));
	live0 = pc_test_tracker_live();
	a = compileA();
	b = compileA();
	check(isHandle(a) && isHandle(b) && indexOf(a) == 0 && indexOf(b) == 1 && generationOf(a) == 1,
	      "handles: the first two: %llx %llx", (unsigned long long)a, (unsigned long long)b);
	check(nonceOf(a) != 0 && nonceOf(a) == nonceOf(b), "handles: the nonce");
	/* forged handles */
	forged = a ^ (INT64_C(1) << 40);
	check(pc_handle_info(forged, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: another nonce");
	check(pc_free(forged) == 0, "handles: free of another nonce");
	check(pc_handle_info(a | (INT64_C(1) << 57), &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: bit 57");
	check(pc_handle_info(a & ~(INT64_C(1) << 56), &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: no tag");
	check(pc_handle_info(-a, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: negative");
	check(pc_handle_info(a + (INT64_C(1) << 20), &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: generation");
	check(pc_handle_info(a + 5000, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: index beyond the table");
	check(pc_handle_info(a + 7, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: a free slot");
	check(pc_handle_info(0, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: 0");
	check(pc_handle_info(1, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: a status");
	check(pc_handle_info(a, &width, &mode, &pairs) == 0, "handles: a is live");
	/* free, double free, FIFO reuse */
	check(pc_free(a) == 1 && pc_free(a) == 0, "handles: free then double free");
	check(pc_handle_info(a, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: a freed handle");
	many = xmalloc(2100 * sizeof *many);
	for (i = 0; i < 62; i++) {
		many[i] = compileA();
		check(indexOf(many[i]) == (uint32_t)i + 2, "handles: FIFO: compile %d got index %u", i,
		      indexOf(many[i]));
	}
	c = compileA();
	check(indexOf(c) == 0 && generationOf(c) == 2, "handles: the freed slot is reused last: %u/%u", indexOf(c),
	      generationOf(c));
	check(pc_handle_info(a, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: the old handle of a reused slot");
	for (i = 62; i < 2000; i++) {
		many[i] = compileA();
		check(isHandle(many[i]), "handles: growth: compile %d", i);
	}
	check(statSlot(0) == 2002, "handles: %llu live", (unsigned long long)statSlot(0));
	for (i = 0; i < 2000; i += 2) {
		check(pc_free(many[i]) == 1, "handles: free %d", i);
	}
	nonce = nonceOf(b);
	check(pc_free_all() == 1002, "handles: free-all");
	check(statSlot(0) == 0, "handles: none live after free-all");
	check(pc_handle_info(b, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: stale after free-all");
	a = compileA();
	check(isHandle(a) && nonceOf(a) != nonce && nonceOf(a) != 0, "handles: free-all draws a new nonce (%u, %u)",
	      nonceOf(a), nonce);
	check(pc_free(b) == 0, "handles: a stale handle is not freed");
	pc_free(a);
	/* shutdown: the next load has another nonce, every handle is stale */
	b = compileA();
	pc_shutdown();
	pc_init(UINT64_C(0x1234567));
	check(pc_handle_info(b, &width, &mode, &pairs) == PC_E_NOTFOUND, "handles: stale after a reload");
	a = compileA();
	check(nonceOf(a) != nonceOf(b), "handles: a reload with the same seed draws another nonce");
	pc_free(a);
	check(pc_test_tracker_live() == live0, "handles: tracker live %zu, was %zu", pc_test_tracker_live(), live0);
	free(many);
}


/*** Budgets ***/

static void
testBudgets(void)
{
	uint32_t info[16];
	int64_t first, *codes;
	uint64_t one, before;
	size_t live0 = pc_test_tracker_live();
	pc_info_t pi;
	char *s;
	pc_text p;
	int i, n, fit;

	/* a large code: about 21 KiB of compiled code */
	s = xmalloc(4000 * 8);
	s[0] = 0;
	for (i = 0; i < 200; i++) {
		sprintf(s + strlen(s), "%sq%04dz", i ? "|" : "", i);
	}
	p = bytes(s);
	before = statSlot(1) + statSlot(2);
	first = comp(&p, 0, 0, 1, info);
	one = statSlot(1) + statSlot(2) - before;
	check(isHandle(first) && one > 1000, "budgets: one code charges %llu bytes", (unsigned long long)one);
	pc_free(first);
	pc_set_budgets(UINT64_C(1) << 20, 0);
	pc_info(&pi);
	check(pi.compiledBudget == UINT64_C(1) << 20, "budgets: the compiled budget is set");
	fit = (int)((UINT64_C(1) << 20) / one);
	codes = xmalloc(((size_t)fit + 2) * sizeof *codes);
	for (n = 0; n < fit + 2; n++) {
		codes[n] = comp(&p, 0, 0, 1, info);
		if (!isHandle(codes[n])) {
			break;
		}
	}
	check(n == fit && codes[n] == PC_OVER_BUDGET, "budgets: %d codes fit (expected %d), then %lld", n, fit,
	      (long long)codes[n]);
	printf("-- budgets: one code %llu bytes, %d fit in 1 MiB, the next is OVER_BUDGET\n", (unsigned long long)one, n);
	check(statSlot(15) > 0, "budgets: refusals counted");
	pc_free(codes[0]);
	codes[0] = comp(&p, 0, 0, 1, info);
	check(isHandle(codes[0]), "budgets: accepted after a free: %lld", (long long)codes[0]);
	for (i = 0; i < n; i++) {
		pc_free(codes[i]);
	}
	free(codes);
	/* a compile may use the remaining compiled budget plus the transient
	   budget: both small refuse a large pattern, and accept a small one */
	pc_set_budgets(2048, 2048);
	first = comp(&p, 0, 0, 1, info);
	check(first == PC_OVER_BUDGET, "budgets: 2 KiB + 2 KiB answers %lld for a large pattern", (long long)first);
	/* the JIT compiler's workspace is transient too: refused, the code stays interpreted */
	pc_set_budgets(8192, 4096);
	first = comp(&p, 0, 0, 1, info);
	check(isHandle(first) && info[8] == 0 && info[6] == (expectJit == 0 ? 4u : wantJitStatus()),
	      "budgets: 8 KiB + 4 KiB answers %lld for a large pattern, JIT status %u", (long long)first, info[6]);
	pc_free(first);
	{
		pc_text small = bytes("a+");

		first = comp(&small, 0, 0, 1, info);
		check(isHandle(first), "budgets: 8 KiB + 4 KiB answers %lld for a small pattern", (long long)first);
		pc_free(first);
	}
	pc_set_budgets(0, 0);
	pc_info(&pi);
	check(pi.compiledBudget == (WASM ? 32u << 20 : 512u << 20), "budgets: defaults restored");
	pc_set_budgets(UINT64_C(1) << 62, UINT64_C(1) << 62);
	pc_info(&pi);
	check(pi.compiledBudget == (WASM ? UINT64_C(256) << 20 : UINT64_C(4) << 30)
	      && pi.transientBudget == (WASM ? UINT64_C(256) << 20 : UINT64_C(4) << 30), "budgets: clamped to the caps");
	pc_set_budgets(0, 0);
	/* an allocation refused in the middle of a compile */
	for (i = 1; i < 40; i++) {
		int64_t h;

		pc_test_refuse_allocations((size_t)i);
		h = comp(&p, 2, 0, 1, info);
		pc_test_refuse_allocations(0);
		check(isHandle(h) || h == PC_OVER_BUDGET, "budgets: refusing allocation %d answers %lld", i, (long long)h);
		pc_free(h);
	}
	free(s);
	check(pc_test_tracker_live() == live0, "budgets: tracker live %zu, was %zu", pc_test_tracker_live(), live0);
}


/*** Messages and UTF-8 ***/

static void
testMessages(void)
{
	char buf[256];
	int n;

	n = pc_error_message(114, buf, sizeof buf);
	check(n > 0 && strcmp(buf, "missing closing parenthesis") == 0, "messages: 114 '%s'", buf);
	n = pc_error_message(-47, buf, sizeof buf);
	check(n > 0 && strcmp(buf, "match limit exceeded") == 0, "messages: -47 '%s'", buf);
	check(pc_error_message(0, buf, sizeof buf) < 0, "messages: 0 is unknown");
	check(pc_error_message(99, buf, sizeof buf) < 0, "messages: 99 is unknown");
	check(pc_error_message(1000, buf, sizeof buf) < 0, "messages: 1000 is unknown");
	check(pc_error_message(-1000, buf, sizeof buf) < 0, "messages: -1000 is unknown");
	n = pc_error_message(114, buf, 8);
	check(n == 7 && strlen(buf) == 7, "messages: truncated to the buffer: %d '%s'", n, buf);
}

/* the characters of pc_utf8_count, written apart: a valid sequence (shortest
   form, no surrogate, at most U+10FFFF), else one byte */
static size_t
refUtf8Length(const uint8_t *p, size_t left)
{
	uint32_t v;
	size_t len, k;

	if (p[0] < 0x80) {
		return 1;
	}
	len = p[0] >= 0xC0 && p[0] < 0xE0 ? 2 : p[0] >= 0xE0 && p[0] < 0xF0 ? 3 : p[0] >= 0xF0 && p[0] < 0xF8 ? 4 : 0;
	if (len == 0 || len > left) {
		return 1;
	}
	v = p[0] & (len == 2 ? 0x1Fu : len == 3 ? 0x0Fu : 0x07u);
	for (k = 1; k < len; k++) {
		if ((p[k] & 0xC0) != 0x80) {
			return 1;
		}
		v = v << 6 | (p[k] & 0x3Fu);
	}
	if (v < (len == 2 ? 0x80u : len == 3 ? 0x800u : 0x10000u) || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
		return 1;
	}
	return len;
}

static size_t
refUtf8Count(const uint8_t *data, size_t a, size_t b)
{
	size_t count = 0;

	while (a < b) {
		a += refUtf8Length(data + a, b - a);
		count++;
	}
	return count;
}

static void
testUtf8(void)
{
	uint8_t data[512];
	uint32_t seed = 12345;
	size_t i, n = sizeof data;
	int round;

	for (round = 0; round < 50; round++) {
		size_t a, b, ref, from, count, want;

		for (i = 0; i < n; i++) {
			seed = seed * 1103515245u + 12345u;
			data[i] = (uint8_t)(seed >> 16);
		}
		a = (seed >> 3) % n;
		b = a + (seed >> 11) % (n - a + 1);
		if (round % 2) {	/* half the rounds valid UTF-8 text, of 1 to 4 bytes a character */
			for (i = 0; i < n; i++) {
				uint8_t r = data[i];

				if (r < 0x80 || i + 3 >= n) {
					data[i] = (uint8_t)(r & 0x7F);
				} else if (r < 0xC0) {
					data[i] = (uint8_t)(0xC2 + r % 30);
					data[++i] = (uint8_t)(0x80 | (r & 0x3F));
				} else if (r < 0xF0) {
					data[i] = 0xE1;
					data[++i] = (uint8_t)(0x80 | (r & 0x3F));
					data[++i] = 0xA9;
				} else {
					data[i] = 0xF0;
					data[++i] = 0x9F;
					data[++i] = 0x98;
					data[++i] = (uint8_t)(0x80 | (r & 0x3F));
				}
			}
		}
		ref = refUtf8Count(data, a, b);
		check(pc_utf8_count(data + a, b - a) == ref, "utf8: count [%zu, %zu)", a, b);
		from = a;
		count = (seed >> 7) % 300;
		want = from;
		for (i = 0; i < count && want < n; i++) {
			want += refUtf8Length(data + want, n - want);
		}
		check(pc_utf8_skip(data, n, from, count) == want, "utf8: skip %zu from %zu", count, from);
	}
	/* invalid bytes count one character each, as PCRE2Utf8 class>>decode: makes them U+FFFD (smalltalk-8) */
	check(pc_utf8_count((const uint8_t *)"\x80\x80" "ab", 4) == 4, "utf8: stray continuation bytes");
	check(pc_utf8_count((const uint8_t *)"a\xE2\x82" "b", 4) == 4, "utf8: a cut sequence");
	check(pc_utf8_count((const uint8_t *)"\xE0\x80\x80\xED\xA0\x80\xC0\xAF\xF4\x90\x80\x80", 12) == 12,
	      "utf8: overlong forms, a surrogate, above U+10FFFF");
	check(pc_utf8_count((const uint8_t *)"\xF4\x8F\xBF\xBF\xED\x9F\xBF", 7) == 2, "utf8: U+10FFFF and U+D7FF");
	check(pc_utf8_skip((const uint8_t *)"\x80\x80" "ab", 4, 0, 2) == 2, "utf8: skip stray continuation bytes");
	check(pc_utf8_skip((const uint8_t *)"\xC3", 1, 0, 1) == 1, "utf8: skip a cut sequence at the end");
	check(pc_utf8_skip(data, 10, 11, 1) == 10, "utf8: skip from beyond the end");
	check(pc_utf8_skip(data, 10, 10, 5) == 10, "utf8: skip from the end");
	check(pc_utf8_skip((const uint8_t *)"\xCE\xBB\xCE\xBB" "a", 5, 0, 2) == 4, "utf8: skip two lambdas");
	check(pc_utf8_count((const uint8_t *)"\xCE\xBB\xCE\xBB" "a", 5) == 3, "utf8: count");
}


/*** Scanning (SPEC 3.6, 3.9.4) ***/

/* a growing list of matches: pairs x 2 offsets each */
typedef struct {
	uint32_t *u;
	size_t n, cap;
	uint32_t pairs;
} Matches;

static void
mput(Matches *m, const uint32_t *record, uint32_t pairs)
{
	if (m->n + 2 * pairs > m->cap) {
		m->cap = (m->n + 2 * pairs) * 2 + 64;
		m->u = realloc(m->u, m->cap * sizeof *m->u);
		if (m->u == NULL) {
			printf("out of memory\n");
			exit(2);
		}
	}
	memcpy(m->u + m->n, record, 2 * pairs * sizeof *record);
	m->n += 2 * pairs;
	m->pairs = pairs;
}

static int
msame(const Matches *a, const Matches *b)
{
	return a->n == b->n && (a->n == 0 || memcmp(a->u, b->u, a->n * sizeof *a->u) == 0);
}

static void
mfree(Matches *m)
{
	free(m->u);
	memset(m, 0, sizeof *m);
}

/* "[s,e) [s,e) ..." of group 0 */
static const char *
mshow(const Matches *m)
{
	static char text[512];
	size_t i, len = 0;

	text[0] = 0;
	for (i = 0; m->pairs && i < m->n && len < sizeof text - 40; i += 2 * m->pairs) {
		len += (size_t)sprintf(text + len, "[%u,%u) ", m->u[i], m->u[i + 1]);
	}
	return text;
}

static uint32_t limitsDefault[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

/* one call: the header in hdr[12] */
static int
scanOnce(int64_t h, const pc_text *s, size_t start, uint32_t options, const uint32_t limits[8], uint32_t max,
         uint32_t hdr[12], Matches *into)
{
	uint32_t headerIn[12] = { 0 }, pairs = 1;
	int width, mode, status;
	uint32_t *buf;
	size_t units;

	if (pc_handle_info(h, &width, &mode, &pairs) != 0) {
		return PC_E_NOTFOUND;
	}
	units = 12 + (size_t)max * 2 * pairs;
	buf = xmalloc(units * sizeof *buf);
	memset(buf, 0xEE, units * sizeof *buf);
	status = pc_scan(h, s, start, options, limits, max, headerIn, buf, units);
	if (status > -1000) {
		uint32_t i;

		memcpy(hdr, buf, 12 * sizeof *hdr);
		for (i = 0; into != NULL && i < buf[0]; i++) {
			mput(into, buf + 12 + (size_t)i * 2 * pairs, pairs);
		}
	}
	free(buf);
	return status;
}

/* every match from start, max per call, resuming as the image does;
   the final status (PC_END or an error); *calls counts the calls,
   *incomplete the INCOMPLETE answers */
static int
findAll(int64_t h, const pc_text *s, size_t start, uint32_t options, const uint32_t limits[8], uint32_t max,
        Matches *into, int *calls, int *incomplete)
{
	uint32_t hdr[12], opts = options;
	size_t pos = start;
	int status, n = 0, inc = 0;

	for (;;) {
		status = scanOnce(h, s, pos, opts, limits, max, hdr, into);
		n++;
		if (status != PC_FULL && status != PC_INCOMPLETE) {
			break;
		}
		inc += status == PC_INCOMPLETE;
		pos = hdr[1];
		opts = (options & ~(uint32_t)PCRE2_NOTEMPTY_ATSTART) | hdr[2];
		if (n > 10000000) {
			break;
		}
	}
	if (calls != NULL) {
		*calls = n;
	}
	if (incomplete != NULL) {
		*incomplete = inc;
	}
	return status;
}

/* the reference: PCRE2 called directly, as the plugin compiles (its own
   options added) and with the image's match options passed every time */
#define REFERENCE(W)                                                                                         \
static int                                                                                                   \
reference##W(const void *pattern, size_t plen, uint32_t options, uint32_t newline, const void *subject,      \
             size_t slen, size_t start, uint32_t matchOptions, Matches *into)                                \
{                                                                                                            \
	pcre2_compile_context_##W *cc = pcre2_compile_context_create_##W(NULL);                                  \
	pcre2_code_##W *code;                                                                                    \
	pcre2_match_data_##W *md;                                                                                \
	PCRE2_SIZE erroroffset, pos = start;                                                                     \
	uint32_t again = matchOptions & PCRE2_NOTEMPTY_ATSTART, base = matchOptions & ~again, pairs, i;          \
	int errorcode, rc;                                                                                       \
                                                                                                             \
	pcre2_set_newline_##W(cc, newline ? newline : PCRE2_NEWLINE_LF);                                         \
	code = pcre2_compile_##W((PCRE2_SPTR##W)pattern, plen, options | PCRE2_USE_OFFSET_LIMIT, &errorcode,     \
	                         &erroroffset, cc);                                                              \
	pcre2_compile_context_free_##W(cc);                                                                      \
	if (code == NULL) {                                                                                      \
		return 1000 + errorcode;                                                                             \
	}                                                                                                        \
	md = pcre2_match_data_create_from_pattern_##W(code, NULL);                                               \
	pairs = pcre2_get_ovector_count_##W(md);                                                                 \
	for (;;) {                                                                                               \
		PCRE2_SIZE *ov;                                                                                      \
		uint32_t rec[512];                                                                                   \
                                                                                                             \
		rc = pcre2_match_##W(code, (PCRE2_SPTR##W)subject, slen, pos, base | again, md, NULL);               \
		if (rc < 0) {                                                                                        \
			break;                                                                                           \
		}                                                                                                    \
		ov = pcre2_get_ovector_pointer_##W(md);                                                              \
		for (i = 0; i < 2 * pairs && i < 512; i++) {                                                         \
			rec[i] = ov[i] == PCRE2_UNSET || i >= 2 * (uint32_t)rc ? PC_UNSET32 : (uint32_t)ov[i];           \
		}                                                                                                    \
		mput(into, rec, pairs);                                                                              \
		if (!pcre2_next_match_##W(md, &pos, &again)) {                                                       \
			rc = PCRE2_ERROR_NOMATCH;                                                                        \
			break;                                                                                           \
		}                                                                                                    \
	}                                                                                                        \
	pcre2_match_data_free_##W(md);                                                                           \
	pcre2_code_free_##W(code);                                                                               \
	return rc == PCRE2_ERROR_NOMATCH ? PC_END : rc;                                                          \
}
REFERENCE(8)
REFERENCE(32)

/* a scan case: pattern and subject as Latin-1 bytes (C escapes), mode,
   compile options, newline, match options */
typedef struct {
	const char *pattern;
	const char *subject;
	int mode;
	uint32_t options;
	uint32_t newline;
	uint32_t matchOptions;
} ScanCase;

static const ScanCase scanCases[] = {
	{ "\\d+", "a12b345", 0, 0, 0, 0 },
	{ "a*", "baaac", 0, 0, 0, 0 },
	{ "x*", "abc", 0, 0, 0, 0 },
	{ "b*", "abc", 0, 0, 0, 0 },
	{ "", "a\r\nb\r\n", 0, 0, PCRE2_NEWLINE_ANYCRLF, 0 },
	{ "(?m)^", "a\r\nb\nc\r", 0, 0, PCRE2_NEWLINE_ANYCRLF, 0 },
	{ "(?m)$", "a\r\nb\nc\r", 0, 0, PCRE2_NEWLINE_ANY, 0 },
	{ "", "a\r\nb", 0, 0, PCRE2_NEWLINE_CRLF, 0 },
	{ "\\w+", "x\xC9\xE9\xDF\xB5\xA0\xFF", 0, PCRE2_UCP, 0, 0 },
	{ "\\w+", "x\xC9\xE9\xDF\xB5\xA0\xFF", 0, 0, 0, 0 },
	{ "\\s", "a\xA0" "b c", 0, PCRE2_UCP, 0, 0 },
	{ "\\s", "a\xA0" "b c", 0, 0, 0, 0 },
	{ "\\xc9", "\xE9\xC9", 0, PCRE2_CASELESS | PCRE2_UCP, 0, 0 },
	{ "\\xc9", "\xE9\xC9", 0, PCRE2_CASELESS, 0, 0 },
	{ "\\p{Lu}", "a\xC9" "b\xDE", 0, 0, 0, 0 },
	{ "(?m)^a", "aXa\na", 0, 0, 0, PCRE2_NOTBOL },
	{ "^a", "aXa", 0, PCRE2_MULTILINE, 0, PCRE2_NOTBOL },
	{ "a$", "aXa", 0, 0, 0, PCRE2_NOTEOL },
	{ "a?", "baab", 0, 0, 0, PCRE2_NOTEMPTY },
	{ "a?", "baab", 0, 0, 0, PCRE2_NOTEMPTY_ATSTART },
	{ "(a)|(b)", "abba", 0, 0, 0, 0 },
	{ "(?<=a)b", "abab", 0, 0, 0, 0 },
	{ "\\bw", "w ww w", 0, 0, 0, 0 },
	{ "(?=(\\w))", "ab", 0, 0, 0, 0 },
	{ "a\\Kb", "abab", 0, 0, 0, 0 },
	{ "\\d+", "12a34", 2, 0, 0, 0 },
	{ "\\w+", "x\xC9\xE9\xDF\xB5\xA0\xFF", 2, PCRE2_UCP, 0, 0 },
	{ "\\w+", "x\xC9\xE9\xDF\xB5\xA0\xFF", 3, PCRE2_UCP, 0, 0 },
	{ "", "ab", 3, 0, 0, 0 },
	{ "a*", "baaac", 2, 0, 0, 0 },
	{ "(?i)\xE9+", "\xC9\xE9x", 2, PCRE2_UCP, 0, 0 },
	{ "\\d", "1a2", 0, 0, 0, PCRE2_ANCHORED },
	{ "\\d", "1a2", 0, 0, 0, PCRE2_ENDANCHORED },
	{ "[a-c]", "xaybzc", 0, 0, 0, PCRE2_NO_JIT },
	{ "(a)(b)?(c)", "acabc", 0, 0, 0, 0 }
};

/* the case in its width: units in buf (bytes) or wbuf (words) */
static const void *
caseUnits(const char *s, int wide, uint32_t *wbuf, size_t *len)
{
	size_t i, n = strlen(s);

	*len = n;
	if (!wide) {
		return s;
	}
	for (i = 0; i < n; i++) {
		wbuf[i] = (unsigned char)s[i];
	}
	return wbuf;
}

static void
testScanCases(Digest *d)
{
	size_t c;

	for (c = 0; c < sizeof scanCases / sizeof scanCases[0]; c++) {
		const ScanCase *k = &scanCases[c];
		int wide = k->mode >= 2, utf = k->mode == 1 || k->mode == 3;
		uint32_t pw[256], sw[256], ctx[8], info[16], hdr[12], max;
		size_t plen, slen;
		const void *pu = caseUnits(k->pattern, wide, pw, &plen), *su = caseUnits(k->subject, wide, sw, &slen);
		pc_text p = wide ? wideN(pw, plen) : bytesN(pu, plen, 0), s = wide ? wideN(sw, slen) : bytesN(su, slen, 0);
		uint32_t refOptions = k->options | (k->options & PCRE2_LITERAL ? 0 : PCRE2_NEVER_BACKSLASH_C)
		                    | (utf ? PCRE2_UTF : PCRE2_NEVER_UTF);
		Matches ref = { 0 }, got = { 0 };
		int refStatus, status;
		int64_t h;

		memcpy(ctx, ctxDefault, sizeof ctx);
		ctx[0] = k->newline;
		ctx[5] = 1;
		h = pc_compile(&p, k->mode, k->options, ctx, info);
		if (!isHandle(h)) {
			check(0, "scan %zu: /%s/ does not compile: %lld", c, k->pattern, (long long)h);
			continue;
		}
		refStatus = wide ? reference32(pu, plen, refOptions, k->newline, su, slen, 0, k->matchOptions, &ref)
		                 : reference8(pu, plen, refOptions, k->newline, su, slen, 0, k->matchOptions, &ref);
		status = findAll(h, &s, 0, k->matchOptions, limitsDefault, 16, &got, NULL, NULL);
		check(status == refStatus && msame(&got, &ref), "scan %zu: /%s/ mode %d: %d %s, reference %d %s", c,
		      k->pattern, k->mode, status, mshow(&got), refStatus, mshow(&ref));
		dput(d, status);
		dput(d, (int64_t)got.n);
		{
			size_t i;

			for (i = 0; i < got.n; i++) {
				dput(d, got.u[i]);
			}
		}
		/* resuming at every buffer size gives the same matches */
		for (max = 1; max <= 5; max++) {
			Matches part = { 0 };

			status = findAll(h, &s, 0, k->matchOptions, limitsDefault, max, &part, NULL, NULL);
			check(status == refStatus && msame(&part, &ref), "scan %zu: /%s/ with max %u: %s", c, k->pattern, max,
			      mshow(&part));
			mfree(&part);
		}
		/* a ByteString subject for a 32-bit code: widened, the same answer */
		if (wide) {
			Matches widened = { 0 };
			pc_text bs = bytes(k->subject);

			status = scanOnce(h, &bs, 0, k->matchOptions, limitsDefault, 65535, hdr, &widened);
			check(status == refStatus && msame(&widened, &ref) && (hdr[4] & PC_H_WIDENED),
			      "scan %zu: /%s/ widened: %d %s flags %#x", c, k->pattern, status, mshow(&widened), hdr[4]);
			mfree(&widened);
		}
		mfree(&ref);
		mfree(&got);
		pc_free(h);
	}
}

static void
testScanSpecific(Digest *d)
{
	uint32_t info[16], limits[8], buf[64], headerIn[12] = { 0 };
	Matches m = { 0 };
	pc_text p, s;
	int64_t h;
	int status, width, mode;
	uint32_t pairs;

	/* 32-bit values beyond Unicode are ordinary characters in mode 2 */
	{
		uint32_t big[] = { 0x110000, 0x3FFFFF, 0xFFFFFFFFu, 'a' };

		p = bytes(".");
		h = comp(&p, 2, PCRE2_UCP, 1, info);
		s = wideN(big, 4);
		status = findAll(h, &s, 0, 0, limitsDefault, 16, &m, NULL, NULL);
		check(status == PC_END && m.n == 8 && m.u[4] == 2 && m.u[5] == 3, "scan: . over 0x110000, 0x3FFFFF, "
		      "0xFFFFFFFF: %d %s", status, mshow(&m));
		dput(d, (int64_t)m.n);
		mfree(&m);
		pc_free(h);
	}
	/* \X: e + U+0301 is one grapheme */
	{
		uint32_t e[] = { 'e', 0x301, 'x' };
		int md;

		p = bytes("\\X");
		for (md = 2; md <= 3; md++) {
			h = comp(&p, md, PCRE2_UCP, 1, info);
			s = wideN(e, 3);
			status = findAll(h, &s, 0, 0, limitsDefault, 16, &m, NULL, NULL);
			check(status == PC_END && m.n == 4 && m.u[1] == 2, "scan: \\X in mode %d: %s", md, mshow(&m));
			mfree(&m);
			pc_free(h);
		}
	}
	/* a* on baaac: [0,0) [1,4) [4,4) [5,5) */
	p = bytes("a*");
	h = comp(&p, 0, 0, 1, info);
	s = bytes("baaac");
	status = findAll(h, &s, 0, 0, limitsDefault, 1, &m, NULL, NULL);
	check(status == PC_END && strcmp(mshow(&m), "[0,0) [1,4) [4,4) [5,5) ") == 0, "scan: a* on baaac: %s", mshow(&m));
	mfree(&m);
	/* the header */
	memset(buf, 0, sizeof buf);
	status = pc_scan(h, &s, 0, 0, limitsDefault, 2, headerIn, buf, 64);
	check(status == PC_FULL && buf[0] == 2 && buf[1] == 4 && buf[2] == 0 && buf[3] == 1 && buf[6] == 1
	      && buf[8] == 0 && buf[12] == 0 && buf[13] == 0 && buf[14] == 1 && buf[15] == 4,
	      "scan: header %u %u %u %u %u", buf[0], buf[1], buf[2], buf[3], buf[6]);
	check(((buf[4] & PC_H_JIT) != 0) == (expectJit == 0), "scan: the JIT flag %#x", buf[4]);
	status = pc_scan(h, &s, 1, 0, limitsDefault, 1, headerIn, buf, 64);
	check(status == PC_FULL && buf[12] == 1 && buf[13] == 4 && buf[1] == 4 && buf[2] == 0,
	      "scan: from 1: [%u,%u) next %u options %#x", buf[12], buf[13], buf[1], buf[2]);
	status = pc_scan(h, &s, 4, 0, limitsDefault, 1, headerIn, buf, 64);
	check(status == PC_FULL && buf[12] == 4 && buf[13] == 4 && buf[1] == 4 && buf[2] == PCRE2_NOTEMPTY_ATSTART,
	      "scan: an empty match at 4: next %u options %#x", buf[1], buf[2]);
	status = pc_scan(h, &s, 4, PCRE2_NOTEMPTY_ATSTART, limitsDefault, 1, headerIn, buf, 64);
	check(status == PC_END && buf[0] == 1 && buf[12] == 5 && buf[13] == 5,
	      "scan: resumed with NOTEMPTY_ATSTART: [%u,%u) next %u options %#x", buf[12], buf[13], buf[1], buf[2]);
	headerIn[6] = 100000;
	pc_scan(h, &s, 0, 0, limitsDefault, 1, headerIn, buf, 64);
	check(buf[6] == 10000, "scan: W clamped to L/1000: %u", buf[6]);
	memcpy(limits, limitsDefault, sizeof limits);
	limits[0] = 500;
	pc_scan(h, &s, 0, 0, limits, 1, headerIn, buf, 64);
	check(buf[6] == 1, "scan: W clamped to 1: %u", buf[6]);
	headerIn[6] = 0;
	/* misuse: nothing written */
	memset(buf, 0x5A, sizeof buf);
	headerIn[8] = 2;
	check(pc_scan(h, &s, 0, 0, limitsDefault, 1, headerIn, buf, 64) == PC_E_RANGE, "scan: resume flag 2");
	headerIn[8] = 0;
	check(pc_scan(h, &s, 6, 0, limitsDefault, 1, headerIn, buf, 64) == PC_E_RANGE, "scan: start beyond the end");
	check(pc_scan(h, &s, 0, PCRE2_PARTIAL_SOFT, limitsDefault, 1, headerIn, buf, 64) == PC_E_OPTION,
	      "scan: PARTIAL_SOFT refused");
	check(pc_scan(h, &s, 0, PCRE2_NO_UTF_CHECK, limitsDefault, 1, headerIn, buf, 64) == PC_E_OPTION,
	      "scan: NO_UTF_CHECK refused");
	check(pc_scan(h, &s, 0, 0, limitsDefault, 0, headerIn, buf, 64) == PC_E_OPTION, "scan: max 0");
	check(pc_scan(h, &s, 0, 0, limitsDefault, 65536, headerIn, buf, 64) == PC_E_OPTION, "scan: max 65536");
	check(pc_scan(h, &s, 0, 0, limitsDefault, 27, headerIn, buf, 64) == PC_E_BUFFER, "scan: a small buffer");
	memcpy(limits, limitsDefault, sizeof limits);
	limits[5] = 8;
	check(pc_scan(h, &s, 0, 0, limits, 1, headerIn, buf, 64) == PC_E_OPTION, "scan: an unknown limits flag");
	limits[5] = 0;
	limits[6] = 1;
	check(pc_scan(h, &s, 0, 0, limits, 1, headerIn, buf, 64) == PC_E_OPTION, "scan: limits[6]");
	{
		uint32_t w[4];
		pc_text ws = wideOf("aa", w);

		check(pc_scan(h, &ws, 0, 0, limitsDefault, 1, headerIn, buf, 64) == PC_E_KIND,
		      "scan: a words subject for an 8-bit code");
	}
	check(buf[0] == 0x5A5A5A5Au && buf[12] == 0x5A5A5A5Au, "scan: misuse wrote into the buffer");
	pc_free(h);
	check(pc_scan(h, &s, 0, 0, limitsDefault, 1, headerIn, buf, 64) == PC_E_NOTFOUND, "scan: a freed handle");
	check(pc_handle_info(h, &width, &mode, &pairs) == PC_E_NOTFOUND, "scan: freed");
	/* a time slice ends a call between matches; the matches are the same */
	{
		size_t n = WASM ? (size_t)1 << 20 : (size_t)4 << 20, i;
		char *digits = xmalloc(n + 1);
		Matches all = { 0 }, sliced = { 0 };
		int calls = 0, incomplete = 0, s1;

		for (i = 0; i < n; i++) {
			digits[i] = (char)('0' + i % 10);
		}
		digits[n] = 0;
		p = bytes("\\d");
		h = comp(&p, 0, 0, 1, info);
		s = bytesN(digits, n, 0);
		status = findAll(h, &s, 0, 0, limitsDefault, 65535, &all, NULL, NULL);
		memcpy(limits, limitsDefault, sizeof limits);
		limits[3] = 1;
		s1 = findAll(h, &s, 0, 0, limits, 65535, &sliced, &calls, &incomplete);
		check(status == PC_END && s1 == PC_END && all.n == 2 * n && msame(&all, &sliced) && incomplete > 0,
		      "scan: 1 ms slices: %d calls, %d INCOMPLETE, %zu matches", calls, incomplete, sliced.n / 2);
		printf("-- scan: \\d over %zu digits with 1 ms slices: %d calls, %d INCOMPLETE\n", n, calls, incomplete);
		mfree(&all);
		mfree(&sliced);
		pc_free(h);
		free(digits);
	}
}

/* UTF-8 subjects (mode 1) and UTF-32 (mode 3): checks and the validated flag */
static void
testScanUtf(Digest *d)
{
	uint32_t info[16], hdr[12], limits[8];
	Matches m = { 0 };
	pc_text p, s;
	int64_t h;
	int status;

	p = bytes("\\w+");
	h = comp(&p, 1, PCRE2_UCP, 1, info);
	s = bytesN("ab \xCE\xBB\xCE\xBC cd", 10, 1);
	status = findAll(h, &s, 0, 0, limitsDefault, 16, &m, NULL, NULL);
	check(status == PC_END && strcmp(mshow(&m), "[0,2) [3,7) [8,10) ") == 0, "utf: \\w+ over UTF-8: %d %s", status,
	      mshow(&m));
	mfree(&m);
	/* invalid UTF-8: an error with the offset of the bad character */
	s = bytesN("ab \xCE\xBB\xFF cd", 9, 1);
	status = scanOnce(h, &s, 0, 0, limitsDefault, 16, hdr, NULL);
	check(status <= PCRE2_ERROR_UTF8_ERR1 && status >= PCRE2_ERROR_UTF8_ERR21 && hdr[5] == 5 && hdr[0] == 0,
	      "utf: invalid UTF-8 answers %d at %u", status, hdr[5]);
	dput(d, status);
	/* a start in the middle of a character */
	s = bytesN("ab \xCE\xBB cd", 8, 1);
	status = scanOnce(h, &s, 4, 0, limitsDefault, 16, hdr, NULL);
	check(status == PCRE2_ERROR_BADUTFOFFSET, "utf: a start inside a character answers %d", status);
	/* the validated flag: honoured for a read-only subject on a boundary */
	memcpy(limits, limitsDefault, sizeof limits);
	limits[5] = PC_L_VALIDATED;
	s.readOnly = 1;
	status = scanOnce(h, &s, 3, 0, limits, 16, hdr, NULL);
	check(status == PC_END && (hdr[4] & PC_H_VALIDATED) && hdr[0] == 2, "utf: validated, read-only: %d %#x %u",
	      status, hdr[4], hdr[0]);
	s.readOnly = 0;
	status = scanOnce(h, &s, 3, 0, limits, 16, hdr, NULL);
	check(status == PC_END && !(hdr[4] & PC_H_VALIDATED), "utf: validated ignored for a writable subject %#x",
	      hdr[4]);
	s.readOnly = 1;
	status = scanOnce(h, &s, 4, 0, limits, 16, hdr, NULL);
	check(status == PCRE2_ERROR_BADUTFOFFSET && !(hdr[4] & PC_H_VALIDATED),
	      "utf: validated ignored inside a character: %d", status);
	/* invalidUtf: skip (MATCH_INVALID_UTF) */
	pc_free(h);
	h = comp(&p, 1, PCRE2_UCP | PCRE2_MATCH_INVALID_UTF, 1, info);
	s = bytesN("ab \xCE\xBB\xFF" "cd", 8, 1);
	status = findAll(h, &s, 0, 0, limitsDefault, 16, &m, NULL, NULL);
	check(status == PC_END && strcmp(mshow(&m), "[0,2) [3,5) [6,8) ") == 0, "utf: MATCH_INVALID_UTF: %d %s", status,
	      mshow(&m));
	dput(d, (int64_t)m.n);
	mfree(&m);
	pc_free(h);
	/* UTF-32 (mode 3): a surrogate is an error, mode 2 takes it */
	{
		uint32_t w[] = { 'a', 0xD800, 'b' };

		h = comp(&p, 3, PCRE2_UCP, 1, info);
		s = wideN(w, 3);
		status = scanOnce(h, &s, 0, 0, limitsDefault, 16, hdr, NULL);
		check(status == PCRE2_ERROR_UTF32_ERR1 && hdr[5] == 1, "utf: a surrogate in mode 3 answers %d at %u", status,
		      hdr[5]);
		pc_free(h);
		h = comp(&p, 2, PCRE2_UCP, 1, info);
		status = findAll(h, &s, 0, 0, limitsDefault, 16, &m, NULL, NULL);
		check(status == PC_END && strcmp(mshow(&m), "[0,1) [2,3) ") == 0, "utf: a surrogate in mode 2: %s",
		      mshow(&m));
		mfree(&m);
		pc_free(h);
	}
	/* a long UTF-8 find-all: calls of 4096 matches with the validated flag
	   cost about one call with the largest buffer (SPEC S-M8); without the
	   flag every call checks the rest of the subject again */
	if (!ASAN && expectJit != 3) {
		size_t n = WASM ? (size_t)4 << 20 : (size_t)16 << 20, i;
		uint8_t *text = xmalloc(n);
		uint64_t t0, tBig, tSmall, tNoFlag;
		int calls;

		for (i = 0; i + 8 <= n; i += 8) {
			memcpy(text + i, "w\xCE\xBB" "rd\xC3\xA9 ", 8);
		}
		for (; i < n; i++) {
			text[i] = ' ';
		}
		h = comp(&p, 1, PCRE2_UCP, 1, info);
		s = bytesN(text, n, 1);
		s.readOnly = 1;
		memcpy(limits, limitsDefault, sizeof limits);
		limits[3] = 0;
		limits[5] = PC_L_VALIDATED;
		t0 = (uint64_t)clock();
		findAll(h, &s, 0, 0, limits, 65535, &m, &calls, NULL);
		tBig = (uint64_t)clock() - t0;
		check(m.n == 2 * (n / 8), "utf: %zu matches", m.n / 2);
		mfree(&m);
		t0 = (uint64_t)clock();
		findAll(h, &s, 0, 0, limits, 4096, &m, &calls, NULL);
		tSmall = (uint64_t)clock() - t0;
		mfree(&m);
		limits[5] = 0;
		t0 = (uint64_t)clock();
		findAll(h, &s, 0, 0, limits, 4096, &m, &calls, NULL);
		tNoFlag = (uint64_t)clock() - t0;
		mfree(&m);
		printf("-- utf: %zu MiB UTF-8 \\w+: max 65535 %.3f s, max 4096 validated %.3f s, unvalidated %.3f s"
		       " (%d calls)\n", n >> 20, (double)tBig / CLOCKS_PER_SEC, (double)tSmall / CLOCKS_PER_SEC,
		       (double)tNoFlag / CLOCKS_PER_SEC, calls);
		check(tSmall < 3 * tBig + CLOCKS_PER_SEC / 100, "utf: validated calls take %.3f s, 3x one big call %.3f s",
		      (double)tSmall / CLOCKS_PER_SEC, 3.0 * (double)tBig / CLOCKS_PER_SEC);
		pc_free(h);
		/* MATCH_INVALID_UTF without the JIT re-checks on every pcre2_match:
		   O(n x matches), bounded here */
		{
			size_t small = WASM ? (size_t)32 << 10 : (size_t)256 << 10;
			double secs;

			h = comp(&p, 1, PCRE2_UCP | PCRE2_MATCH_INVALID_UTF, 1, info);
			s = bytesN(text, small, 1);
			limits[5] = PC_L_NOJIT;
			t0 = (uint64_t)clock();
			status = findAll(h, &s, 0, 0, limits, 4096, &m, &calls, NULL);
			secs = (double)((uint64_t)clock() - t0) / CLOCKS_PER_SEC;
			printf("-- utf: MATCH_INVALID_UTF without the JIT over %zu KiB: %zu matches in %.3f s\n", small >> 10,
			       m.n / 2, secs);
			check(status == PC_END && secs < (WASM ? 20.0 : 10.0), "utf: MATCH_INVALID_UTF took %.3f s", secs);
			mfree(&m);
			pc_free(h);
		}
		free(text);
	}
}

/* match limits, heap limit, the JIT stack retry and the interpreter fallback */
static void
testScanLimits(Digest *d)
{
	uint32_t info[16], hdr[12], limits[8];
	size_t n = (size_t)1 << 20;
	char *subject, s30[40];
	pc_text p, s;
	int64_t h;
	int status;

	p = bytes("^(\\w+\\s?)*$");
	memset(s30, 'a', 30);
	s30[30] = '!';
	s30[31] = 0;
	s = bytes(s30);
	h = comp(&p, 0, 0, 1, info);
	status = scanOnce(h, &s, 0, 0, limitsDefault, 16, hdr, NULL);
	check(status == PCRE2_ERROR_MATCHLIMIT, "limits: catastrophic answers %d", status);
	status = scanOnce(h, &s, 0, PCRE2_NO_JIT, limitsDefault, 16, hdr, NULL);
	check(status == PCRE2_ERROR_MATCHLIMIT, "limits: catastrophic without the JIT answers %d", status);
	dput(d, status);
	pc_free(h);
	/* ^((a)|b)*c over 1 MiB of a */
	subject = xmalloc(n);
	memset(subject, 'a', n);
	s = bytesN(subject, n, 0);
	p = bytes("^((a)|b)*c");
	h = comp(&p, 0, 0, 1, info);
	memcpy(limits, limitsDefault, sizeof limits);
	limits[2] = 65536;	/* 64 MiB of heap frames */
	status = scanOnce(h, &s, 0, PCRE2_NO_JIT, limits, 1, hdr, NULL);
	check(status == PCRE2_ERROR_HEAPLIMIT || (WASM && status == PCRE2_ERROR_NOMEMORY),
	      "limits: the interpreter answers %d (heap limit)", status);
	/* frames hygiene: the match data that grew its heap frames is not kept */
	check(statSlot(3) < ((uint64_t)1 << 20), "limits: %llu transient bytes kept after the call",
	      (unsigned long long)statSlot(3));
	status = scanOnce(h, &s, 0, 0, limits, 1, hdr, NULL);
	if (expectJit == 0) {
		check(status == PCRE2_ERROR_HEAPLIMIT && (hdr[4] & PC_H_JITSTACK) && (hdr[4] & PC_H_FALLBACK),
		      "limits: JIT: stack retry, then the interpreter: %d, flags %#x", status, hdr[4]);
		/* the next call with the code flagged: no new retry, the fallback again */
		status = scanOnce(h, &s, 0, 0, limits, 1, hdr, NULL);
		check(status == PCRE2_ERROR_HEAPLIMIT && !(hdr[4] & PC_H_JITSTACK) && (hdr[4] & PC_H_FALLBACK),
		      "limits: JIT again: %d, flags %#x", status, hdr[4]);
		/* a bigger JIT stack: recreated, the JIT finds no match */
		limits[4] = 256 << 10;
		status = scanOnce(h, &s, 0, 0, limits, 1, hdr, NULL);
		check(status == PC_END && !(hdr[4] & PC_H_FALLBACK) && (hdr[4] & PC_H_JIT),
		      "limits: a 256 MiB JIT stack: %d, flags %#x", status, hdr[4]);
	} else {
		check(status == PCRE2_ERROR_HEAPLIMIT || (WASM && status == PCRE2_ERROR_NOMEMORY),
		      "limits: no JIT: %d", status);
	}
	/* the transient budget bounds the heap frames */
	pc_set_budgets(0, (uint64_t)1 << 20);
	memcpy(limits, limitsDefault, sizeof limits);
	status = scanOnce(h, &s, 0, PCRE2_NO_JIT, limits, 1, hdr, NULL);
	check(status == PCRE2_ERROR_HEAPLIMIT || (status == PCRE2_ERROR_NOMEMORY && (hdr[4] & PC_H_BUDGET)),
	      "limits: a 1 MiB transient budget answers %d, flags %#x", status, hdr[4]);
	pc_set_budgets(0, 0);
	pc_free(h);
	free(subject);
}

static void
testScan(Digest *d)
{
	uint64_t before[PC_STAT_SLOTS], after[PC_STAT_SLOTS];

	pc_stats(before);
	testScanCases(d);
	testScanSpecific(d);
	testScanUtf(d);
	testScanLimits(d);
	pc_stats(after);
	check(after[9] > before[9] && after[10] > before[10] && after[19] == 0, "scan: statistics");
}


/*** Windows (SPEC 3.6.1 for JIT code only, section 10) ***/

/* one call as the image makes it within an operation: the header's [6]
   (W) passed back in *window */
static int
scanW(int64_t h, const pc_text *s, size_t start, uint32_t options, const uint32_t limits[8], uint32_t max,
      uint32_t *window, uint32_t hdr[12], Matches *into)
{
	uint32_t headerIn[12] = { 0 }, pairs = 1;
	int width, mode, status;
	uint32_t *buf;
	size_t units;

	if (pc_handle_info(h, &width, &mode, &pairs) != 0) {
		return PC_E_NOTFOUND;
	}
	headerIn[6] = *window;
	units = 12 + (size_t)max * 2 * pairs;
	buf = xmalloc(units * sizeof *buf);
	status = pc_scan(h, s, start, options, limits, max, headerIn, buf, units);
	if (status > -1000) {
		uint32_t i;

		memcpy(hdr, buf, 12 * sizeof *hdr);
		*window = buf[6];
		for (i = 0; into != NULL && i < buf[0]; i++) {
			mput(into, buf + 12 + (size_t)i * 2 * pairs, pairs);
		}
	}
	free(buf);
	return status;
}

/* what a find-all saw besides its matches */
typedef struct {
	int calls, incomplete;
	uint32_t flags;         /* the header flags of every call, or'ed */
	uint32_t worstUs;       /* the longest call (header [7]) */
	uint32_t retries;       /* header [9], summed */
} Run;

/* every match from start as the image finds them: W passed back, the
   options of [2]; stops after stopAfter INCOMPLETE answers (0: never) */
static int
findAllW(int64_t h, const pc_text *s, size_t start, uint32_t options, const uint32_t limits[8], uint32_t max,
         Matches *into, Run *run, int stopAfter)
{
	uint32_t hdr[12], opts = options, window = 0;
	size_t pos = start;
	int status;

	memset(run, 0, sizeof *run);
	for (;;) {
		status = scanW(h, s, pos, opts, limits, max, &window, hdr, into);
		run->calls++;
		if (status <= -1000) {
			break;
		}
		run->flags |= hdr[4];
		run->retries += hdr[9];
		if (hdr[7] > run->worstUs) {
			run->worstUs = hdr[7];
		}
		if (status != PC_FULL && status != PC_INCOMPLETE) {
			break;
		}
		if (status == PC_INCOMPLETE && ++run->incomplete == stopAfter) {
			break;
		}
		pos = hdr[1];
		opts = (options & ~(uint32_t)PCRE2_NOTEMPTY_ATSTART) | hdr[2];
		if (run->calls > 10000000) {
			break;
		}
	}
	return status;
}

/* a deterministic generator (xorshift64*) */
static uint64_t rngState;

static uint32_t
rng(void)
{
	rngState ^= rngState >> 12;
	rngState ^= rngState << 25;
	rngState ^= rngState >> 27;
	return (uint32_t)((rngState * UINT64_C(2685821657736338717)) >> 32);
}

/* the alphabets of the generated subjects */
enum { K_LATIN1, K_UTF8, K_UTF8_INVALID, K_WIDE };

/* a subject of about n units made of tokens of the alphabet kind: bytes
   (kinds 0-2) in *b or units in *w; answers the length */
static size_t
genSubject(int kind, uint64_t seed, size_t n, uint8_t *b, uint32_t *w)
{
	static const char *const latin1[] = {
		"a", "b", "ab", "aab", "w ", "word ", "Z1", "z2", "12", "3", "q", "x", "c", "d", " ", "\r\n", "\n", "\r",
		"\xC9", "\xE9", "!", "bb", "cd", "\t"
	};
	static const char *const utf8[] = { "\xCE\xBB", "\xC3\xA9", "\xE6\x97\xA5", "\xF0\x9F\x98\x80" };
	static const char *const invalid[] = { "\x80", "\xFF", "\xE2\x82", "\xC3" };
	static const uint32_t wide[] = { 0x3BB, 0x65E5, 0x1F600, 0xC9, 0xE9, 0x301 };
	size_t len = 0, nl = sizeof latin1 / sizeof latin1[0];

	rngState = seed * UINT64_C(0x9E3779B97F4A7C15) + 1;
	while (len < n) {
		uint32_t r = rng() % 100;
		const char *t;
		size_t k;

		if (kind == K_WIDE && r < 12) {
			w[len++] = wide[rng() % (sizeof wide / sizeof wide[0])];
			continue;
		}
		if ((kind == K_UTF8 || kind == K_UTF8_INVALID) && r < 12) {
			t = utf8[rng() % 4];
		} else if (kind == K_UTF8_INVALID && r < 18) {
			t = invalid[rng() % 4];
		} else {
			t = latin1[rng() % nl];
			if (kind != K_LATIN1 && kind != K_WIDE && (unsigned char)t[0] >= 0x80) {
				t = "e";	/* raw Latin-1 is not UTF-8 */
			}
		}
		for (k = 0; t[k] != 0; k++) {
			if (kind == K_WIDE) {
				w[len++] = (unsigned char)t[k];
			} else {
				b[len++] = (uint8_t)t[k];
			}
		}
	}
	return len;
}

typedef struct {
	const char *pattern;
	int mode;
	uint32_t options;
	uint32_t newline;
	uint32_t matchOptions;
	int kind;               /* K_* */
	int windowable;
	int jitDependent;       /* PCRE2's JIT and interpreter answer differently: no interpreter
	                           reference, not in the digest ((*LIMIT_MATCH=) counts differently;
	                           with MATCH_INVALID_UTF the JIT finds empty matches inside a
	                           truncated sequence and at the end after one, "a\xE2\x82b" and
	                           "a\xC3", that the interpreter does not) */
} WindowCase;

#define CRLF_ PCRE2_NEWLINE_CRLF
#define ANYCRLF_ PCRE2_NEWLINE_ANYCRLF
#define ANY_ PCRE2_NEWLINE_ANY
static const WindowCase windowCases[] = {
	{ "\\d+", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "\\bw\\w*", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "(?<=a)b", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "(?<=ab|c)d*", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "(?m)^\\w", 0, 0, ANYCRLF_, 0, K_LATIN1, 1, 0 },
	{ "(?m)^", 0, 0, ANYCRLF_, 0, K_LATIN1, 1, 0 },
	{ "(?m)$", 0, 0, ANY_, 0, K_LATIN1, 1, 0 },
	{ "", 0, 0, CRLF_, 0, K_LATIN1, 1, 0 },
	{ "a*", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "x*", 0, 0, ANYCRLF_, 0, K_LATIN1, 1, 0 },
	{ "Z\\d", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "z\\d", 0, PCRE2_CASELESS, 0, 0, K_LATIN1, 1, 0 },
	{ "[xyz]+q?", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "a.*q", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "\\d+q", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "(?m)^ab", 0, 0, CRLF_, 0, K_LATIN1, 1, 0 },
	{ "ab|cd|wo", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "(a|b)*?c", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "[\\x00-\\x0c]", 0, 0, ANYCRLF_, 0, K_LATIN1, 1, 0 },
	{ "\\s", 0, 0, CRLF_, 0, K_LATIN1, 1, 0 },
	{ "\\R", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "(?=(\\w))", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "a\\Kb", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ "(?<n>\\w)\\k<n>", 0, 0, 0, 0, K_LATIN1, 1, 0 },
	{ ".*x", 0, 0, ANYCRLF_, 0, K_LATIN1, 1, 0 },
	{ "\\w+", 0, PCRE2_ENDANCHORED, 0, 0, K_LATIN1, 1, 0 },
	{ "\\w+", 0, PCRE2_UCP, 0, 0, K_LATIN1, 1, 0 },
	{ "(*LIMIT_MATCH=40)(a|b)*c", 0, 0, 0, 0, K_LATIN1, 1, 1 },
	{ "a?", 0, 0, 0, PCRE2_NOTEMPTY, K_LATIN1, 1, 0 },
	{ "(?m)^a", 0, 0, 0, PCRE2_NOTBOL, K_LATIN1, 1, 0 },
	{ "\\w+", 1, PCRE2_UCP, 0, 0, K_UTF8, 1, 0 },
	{ ".", 1, 0, ANYCRLF_, 0, K_UTF8, 1, 0 },
	{ "", 1, 0, CRLF_, 0, K_UTF8, 1, 0 },
	{ "(?<=\\x{3bb})\\w", 1, PCRE2_UCP, 0, 0, K_UTF8, 1, 0 },
	{ "\\w+", 1, PCRE2_UCP | PCRE2_MATCH_INVALID_UTF, 0, 0, K_UTF8_INVALID, 1, 0 },
	{ "", 1, PCRE2_MATCH_INVALID_UTF, 0, 0, K_UTF8_INVALID, 1, 1 },
	{ "\\b", 1, PCRE2_UCP | PCRE2_MATCH_INVALID_UTF, 0, 0, K_UTF8_INVALID, 1, 1 },
	{ "\\p{L}+", 2, PCRE2_UCP, 0, 0, K_WIDE, 1, 0 },
	{ "(?i)\\x{e9}", 2, PCRE2_UCP, 0, 0, K_WIDE, 1, 0 },
	{ "\\X", 3, PCRE2_UCP, 0, 0, K_WIDE, 1, 0 },
	{ "", 3, 0, CRLF_, 0, K_WIDE, 1, 0 },
	{ "(*COMMIT)a+b", 0, 0, 0, 0, K_LATIN1, 0, 0 },
	{ "a+(*SKIP)b", 0, 0, 0, 0, K_LATIN1, 0, 0 },
	{ "\\Gx", 0, 0, 0, 0, K_LATIN1, 0, 0 },
	{ "(*NOTEMPTY_ATSTART)a*", 0, 0, 0, 0, K_LATIN1, 0, 0 },
	{ "\\d", 0, PCRE2_FIRSTLINE, ANYCRLF_, 0, K_LATIN1, 0, 0 },
	{ "^\\w+", 0, 0, 0, 0, K_LATIN1, 0, 0 },
	{ ".*x", 0, PCRE2_DOTALL, 0, 0, K_LATIN1, 0, 0 }
};

/* windowed scans (W forced to 1, 2, 3, 64, and adaptive) answer exactly
   what the unwindowed scan answers, and the PCRE2 reference loop */
static void
testWindowCases(Digest *d)
{
	static const uint32_t forcedWindows[] = { 1, 2, 3, 64, 0 };
	size_t c, n = 2048;	/* the same in every lane: the answers go into the digest */
	uint8_t *b = xmalloc(n + 8);
	uint32_t *w = xmalloc((n + 8) * sizeof *w);
	int windowedRuns = 0;

	for (c = 0; c < sizeof windowCases / sizeof windowCases[0]; c++) {
		const WindowCase *k = &windowCases[c];
		int wide = k->mode >= 2, utf = k->mode == 1 || k->mode == 3, seed;
		uint32_t pw[256], info[16], ctx[8], limits[8];
		size_t plen;
		const void *pu = caseUnits(k->pattern, wide, pw, &plen);
		pc_text p = wide ? wideN(pw, plen) : bytesN(pu, plen, 0);
		uint32_t refOptions = k->options | PCRE2_NEVER_BACKSLASH_C | (utf ? PCRE2_UTF : PCRE2_NEVER_UTF);
		int64_t h;

		memcpy(ctx, ctxDefault, sizeof ctx);
		ctx[0] = k->newline;
		ctx[5] = 1;
		h = pc_compile(&p, k->mode, k->options, ctx, info);
		if (!isHandle(h)) {
			check(0, "windows %zu: /%s/ does not compile: %lld", c, k->pattern, (long long)h);
			continue;
		}
		check(((info[15] & PC_INFO_WINDOWABLE) != 0) == (k->windowable && expectJit == 0),
		      "windows %zu: /%s/ windowable flag %#x", c, k->pattern, info[15]);
		for (seed = 1; seed <= 2; seed++) {
			size_t len = genSubject(k->kind, (uint64_t)(c * 7 + (size_t)seed), n, b, w), f;
			pc_text s = wide ? wideN(w, len) : bytesN(b, len, k->mode == 1);
			Matches unwindowed = { 0 }, ref = { 0 };
			Run run;
			int status, refStatus;

			memcpy(limits, limitsDefault, sizeof limits);
			limits[5] = PC_L_NOWINDOWS;
			status = findAllW(h, &s, 0, k->matchOptions, limits, 7, &unwindowed, &run, 0);
			check(!(run.flags & PC_H_WINDOWS), "windows %zu: /%s/ windowed with PC_L_NOWINDOWS", c, k->pattern);
			if (!k->jitDependent) {
				refStatus = wide ? reference32(pu, plen, refOptions, k->newline, w, len, 0, k->matchOptions, &ref)
				                 : reference8(pu, plen, refOptions, k->newline, b, len, 0, k->matchOptions, &ref);
				check(status == refStatus && msame(&unwindowed, &ref),
				      "windows %zu: /%s/ seed %d unwindowed %d (%zu units), reference %d (%zu)", c, k->pattern, seed,
				      status, unwindowed.n, refStatus, ref.n);
				mfree(&ref);
			}
			for (f = 0; !k->jitDependent && f < unwindowed.n; f++) {
				dput(d, unwindowed.u[f]);
			}
			if (!k->jitDependent) {
				dput(d, status);
				dput(d, (int64_t)unwindowed.n);
			}
			for (f = 0; f < sizeof forcedWindows / sizeof forcedWindows[0]; f++) {
				Matches windowed = { 0 };
				int st;

				memcpy(limits, limitsDefault, sizeof limits);
				pc_test_force_window(forcedWindows[f]);
				limits[3] = forcedWindows[f] != 0 ? 0 : 1;	/* adaptive: 1 ms slices */
				st = findAllW(h, &s, 0, k->matchOptions, limits, f % 2 ? 7 : 1000, &windowed, &run, 0);
				pc_test_force_window(0);
				check(st == status && msame(&windowed, &unwindowed),
				      "windows %zu: /%s/ seed %d W %u: %d (%zu units), unwindowed %d (%zu)", c, k->pattern, seed,
				      forcedWindows[f], st, windowed.n, status, unwindowed.n);
				check(((run.flags & PC_H_WINDOWS) != 0) == (k->windowable && expectJit == 0),
				      "windows %zu: /%s/ W %u: flags %#x", c, k->pattern, forcedWindows[f], run.flags);
				windowedRuns += (run.flags & PC_H_WINDOWS) != 0;
				mfree(&windowed);
			}
			mfree(&unwindowed);
		}
		pc_free(h);
	}
	printf("-- windows: %zu patterns x 2 subjects of %zu units, W 1 2 3 64 adaptive: %d windowed runs\n",
	       sizeof windowCases / sizeof windowCases[0], n, windowedRuns);
	free(b);
	free(w);
}

/* window boundaries next to the end, CR LF and UTF-8 characters (S-m2):
   every W from 1 to 7 gives the unwindowed answer */
static void
testWindowEdges(Digest *d)
{
	static const struct { const char *pattern; int mode; uint32_t newline; const char *subject; } cases[] = {
		{ "(?m)^", 0, PCRE2_NEWLINE_ANYCRLF, "a\r" }, { "(?m)^", 0, PCRE2_NEWLINE_ANYCRLF, "a\r\n" },
		{ "", 0, PCRE2_NEWLINE_CRLF, "\r\n\r\n" }, { "(?m)$", 0, PCRE2_NEWLINE_ANY, "\r" },
		{ "[\\x00-\\x0c]", 0, PCRE2_NEWLINE_ANYCRLF, "ab\r\nc\r\n" }, { "", 1, PCRE2_NEWLINE_CRLF, "\xCE\xBB\r\n\xE6\x97\xA5" },
		{ ".", 1, 0, "a\xF0\x9F\x98\x80" "b\xCE\xBB" }, { "(?m)^.", 1, PCRE2_NEWLINE_ANYCRLF, "\xCE\xBB\r\n\xCE\xBB\r" },
		/* runs of CR LF pairs (c-engine-1: windows end before a pair's CR, or on it after an earlier pair) */
		{ "(?m)^", 0, PCRE2_NEWLINE_ANYCRLF, "a\r\n\r\n\r\nb\r\n\r\n" }, { "", 0, PCRE2_NEWLINE_CRLF, "\r\n\r\n\r\n\r\nx" },
		{ "(?m)$", 0, PCRE2_NEWLINE_ANY, "\r\n\r\n\r\n\r" }, { "x*", 0, PCRE2_NEWLINE_ANYCRLF, "\r\n\r\nx\r\n\r\n" },
		{ "[\\x00-\\x0c]", 0, PCRE2_NEWLINE_ANYCRLF, "\r\n\r\n\r\na\r\n\r\n" }, { "\\s", 0, PCRE2_NEWLINE_ANYCRLF, "x\r\n\r\n\r\ny" },
		{ "\\n", 0, PCRE2_NEWLINE_ANYCRLF, "\r\n\r\n\r\n" }, { "(?m)^\\s*$", 0, PCRE2_NEWLINE_ANYCRLF, "a\r\n\r\n \r\n\r\nb" },
		{ "(?m)^", 0, PCRE2_NEWLINE_ANYCRLF, "\r\r\n\n\r\n\r\r\n" }, { ".*", 0, PCRE2_NEWLINE_ANYCRLF, "ab\r\n\r\ncd\r\n" },
		{ "(?m)^.", 1, PCRE2_NEWLINE_ANYCRLF, "\xCE\xBB\r\n\r\n\xCE\xBB\r\n\r\n\xE6\x97\xA5" },
		{ "", 1, PCRE2_NEWLINE_ANY, "\r\n\xCE\xBB\r\n\r\n\xF0\x9F\x98\x80\r\n" }
	};
	size_t c;
	uint32_t wf;

	for (c = 0; c < sizeof cases / sizeof cases[0]; c++) {
		pc_text p = bytes(cases[c].pattern), s = bytes(cases[c].subject);
		uint32_t ctx[8], info[16], limits[8];
		Matches ref = { 0 };
		Run run;
		int64_t h;
		int status;

		memcpy(ctx, ctxDefault, sizeof ctx);
		ctx[0] = cases[c].newline;
		ctx[5] = 1;
		s.isByteArray = cases[c].mode == 1;
		h = pc_compile(&p, cases[c].mode, 0, ctx, info);
		memcpy(limits, limitsDefault, sizeof limits);
		limits[5] = PC_L_NOWINDOWS;
		status = findAllW(h, &s, 0, 0, limits, 16, &ref, &run, 0);
		dput(d, status);
		dput(d, (int64_t)ref.n);
		for (wf = 1; wf <= 7; wf++) {
			Matches m = { 0 };
			int st;

			memcpy(limits, limitsDefault, sizeof limits);
			limits[3] = 0;
			pc_test_force_window(wf);
			st = findAllW(h, &s, 0, 0, limits, 16, &m, &run, 0);
			pc_test_force_window(0);
			check(st == status && msame(&m, &ref), "window edges %zu: /%s/ W %u: %s, unwindowed %s", c,
			      cases[c].pattern, wf, mshow(&m), mshow(&ref));
			mfree(&m);
		}
		mfree(&ref);
		pc_free(h);
	}
}

/* the time of one call (header [7], microseconds) of h on s from start,
   unwindowed, with the match limit of limits[0] */
static uint32_t
oneCallUs(int64_t h, const pc_text *s, size_t start, uint32_t matchLimit, int *status)
{
	uint32_t limits[8], hdr[12], window = 0;

	memcpy(limits, limitsDefault, sizeof limits);
	limits[0] = matchLimit;
	limits[5] = PC_L_NOWINDOWS;
	*status = scanW(h, s, start, 0, limits, 16, &window, hdr, NULL);
	return hdr[7];
}

/* T(L): one start position at the match limit L (U4: ^(\w+\s?)*$ on 30 a
   and a !), unwindowed; the code is compiled with the JIT when it works */
static uint32_t
tOfL(uint32_t matchLimit)
{
	char s30[40];
	uint32_t info[16], us;
	pc_text p = bytes("^(\\w+\\s?)*$"), s;
	int64_t h = comp(&p, 0, 0, 1, info);
	int status;

	memset(s30, 'a', 30);
	s30[30] = '!';
	s30[31] = 0;
	s = bytes(s30);
	us = oneCallUs(h, &s, 0, matchLimit, &status);
	check(status == PCRE2_ERROR_MATCHLIMIT, "T(L): %d", status);
	pc_free(h);
	return us;
}

/* window bounds (S-M1, P-M2): catastrophic positions after 10,000 cheap
   ones with matches; the windowed calls answer what the unwindowed scan
   answers, and no call takes longer than the slice + 2 T(L) */
static void
testWindowBounds(Digest *d)
{
	size_t cheap = 10000, n = cheap + 92, i;
	char *subject = xmalloc(n + 1);
	uint32_t info[16], limits[8], tl, slice = (uint32_t)(WASM ? 20000 : 50000);
	Matches unwindowed = { 0 }, windowed = { 0 };
	pc_text p = bytes("(\\d)|(a+)+b"), s;
	Run run, ref;
	int64_t h;
	int status, st;

	for (i = 0; i < cheap; i++) {
		subject[i] = i % 100 == 0 ? '1' : 'c';	/* 100 matches, W grows between them */
	}
	memset(subject + cheap, 'a', 90);
	subject[cheap + 90] = 'c';
	subject[cheap + 91] = 'b';
	subject[n] = 0;
	s = bytesN(subject, n, 0);
	h = comp(&p, 0, 0, 1, info);
	tl = oneCallUs(h, &s, cheap, 0, &status);
	check(status == PCRE2_ERROR_MATCHLIMIT, "window bounds: one catastrophic position answers %d", status);
	memcpy(limits, limitsDefault, sizeof limits);
	limits[5] = PC_L_NOWINDOWS;
	status = findAllW(h, &s, 0, 0, limits, 65535, &unwindowed, &ref, 0);
	memcpy(limits, limitsDefault, sizeof limits);
	limits[3] = PC_UNSET32;	/* the default slice */
	st = findAllW(h, &s, 0, 0, limits, 65535, &windowed, &run, 0);
	check(status == PCRE2_ERROR_MATCHLIMIT && st == status && msame(&windowed, &unwindowed)
	      && unwindowed.n == cheap / 100 * 6, "window bounds: %d (%zu matches), unwindowed %d (%zu)", st,
	      windowed.n / 6, status, unwindowed.n / 6);
	check(run.worstUs <= slice + 2 * tl + 5000, "window bounds: a call took %u us, slice %u + 2 T(L) %u",
	      run.worstUs, slice, 2 * tl);
	if (expectJit == 0) {
		check((run.flags & PC_H_WINDOWS) && run.retries > 0, "window bounds: windows %#x, %u retries", run.flags,
		      run.retries);
	}
	printf("-- window bounds: T(L) %.1f ms; windowed %d calls (%d INCOMPLETE, %u window retries), worst %.1f ms;"
	       " unwindowed %d calls, worst %.1f ms\n", tl / 1000.0, run.calls, run.incomplete, run.retries,
	       run.worstUs / 1000.0, ref.calls, ref.worstUs / 1000.0);
	dput(d, status);
	mfree(&unwindowed);
	mfree(&windowed);
	pc_free(h);
	free(subject);
}

/* (\w+\s?)*$ (U4, P-m4): on 1.5 KiB with a 50 ms slice the same answer as
   unsliced; the 16 KiB search with the JIT, stopped after 3 INCOMPLETE
   answers, has no call longer than the slice + 2 T(L) */
static void
testRedos(Digest *d)
{
	size_t n = 1536, i;
	char *subject = xmalloc((16 << 10) + 1);
	uint32_t info[16], limits[8];
	Matches sliced = { 0 }, whole = { 0 };
	pc_text p = bytes("(\\w+\\s?)*$"), s;
	Run run;
	int64_t h = comp(&p, 0, 0, 1, info);
	int status, st;

	for (i = 0; i < n; i++) {
		subject[i] = i % 11 == 10 ? '!' : 'a';
	}
	s = bytesN(subject, n, 0);
	memcpy(limits, limitsDefault, sizeof limits);
	limits[5] = PC_L_NOWINDOWS;
	status = findAllW(h, &s, 0, 0, limits, 16, &whole, &run, 0);
	limits[3] = 50;
	limits[5] = 0;
	st = findAllW(h, &s, 0, 0, limits, 16, &sliced, &run, 0);
	check(status == PC_END && st == status && msame(&sliced, &whole) && whole.n > 0,
	      "redos: 1.5 KiB sliced %d %s, unsliced %d %s", st, mshow(&sliced), status, mshow(&whole));
	dput(d, status);
	dput(d, (int64_t)whole.n);
	mfree(&sliced);
	mfree(&whole);
	if (expectJit == 0) {
		uint32_t tl = tOfL(0), slice = 50000;

		n = 16 << 10;
		for (i = 0; i < n; i++) {
			subject[i] = i % 19 == 18 ? '!' : 'a';
		}
		s = bytesN(subject, n, 0);
		memcpy(limits, limitsDefault, sizeof limits);
		limits[3] = 50;
		st = findAllW(h, &s, 0, 0, limits, 16, &sliced, &run, 3);
		check(st == PC_INCOMPLETE && run.incomplete == 3 && run.worstUs <= slice + 2 * tl + 5000,
		      "redos: 16 KiB with the JIT: %d after %d calls, worst %u us, slice + 2 T(L) %u", st, run.calls,
		      run.worstUs, slice + 2 * tl);
		printf("-- redos: 16 KiB (a x 18 !) with the JIT, 50 ms slices: %d calls to 3 INCOMPLETE, worst %.1f ms,"
		       " T(L) %.1f ms\n", run.calls, run.worstUs / 1000.0, tl / 1000.0);
		mfree(&sliced);
	}
	pc_free(h);
	free(subject);
}

/* a long run of CR LF pairs (c-engine-1): before the fix one window took
   the whole run, every CR at the full limit, so one call lasted the whole
   search.  (?:\s|x)*(?:\s|x)*\d with ANYCRLF over N pairs, 10 ms slices,
   with the JIT: the same answers as unwindowed, and no call much longer
   than the slowest call over N spaces and tabs (the same costs without CR
   LF pairs) */
static void
testWindowCrlfRun(Digest *d)
{
	size_t pairs = expectJit == 0 ? 400 : 100, n = 2 * pairs, i, k;	/* the interpreter: O(n^3), no windows */
	char *subject = xmalloc(n + 1);
	uint32_t ctx[8], info[16], limits[8], worst[2] = { 0, 0 };
	pc_text p = bytes("(?:\\s|x)*(?:\\s|x)*\\d"), s;
	int64_t h;

	memcpy(ctx, ctxDefault, sizeof ctx);
	ctx[0] = PCRE2_NEWLINE_ANYCRLF;
	ctx[5] = 1;
	h = pc_compile(&p, 0, 0, ctx, info);
	for (k = 0; k < 2; k++) {
		Matches whole = { 0 }, sliced = { 0 };
		Run run, ref;
		int status, st;

		for (i = 0; i < n; i++) {
			subject[i] = k == 0 ? (i % 2 ? '\t' : ' ') : (i % 2 ? '\n' : '\r');
		}
		s = bytesN(subject, n, 0);
		memcpy(limits, limitsDefault, sizeof limits);
		limits[5] = PC_L_NOWINDOWS;
		status = findAllW(h, &s, 0, 0, limits, 16, &whole, &ref, 0);
		memcpy(limits, limitsDefault, sizeof limits);
		limits[3] = 10;
		st = findAllW(h, &s, 0, 0, limits, 16, &sliced, &run, 0);
		check(st == status && msame(&sliced, &whole), "crlf run %zu: sliced %d %s, unsliced %d %s", k, st,
		      mshow(&sliced), status, mshow(&whole));
		dput(d, status);
		worst[k] = run.worstUs;
		printf("-- crlf run: %zu %s: unwindowed 1 call of %.1f ms; 10 ms slices: %d calls, worst %.1f ms, flags %#x\n",
		       pairs, k == 0 ? "space tab pairs" : "CR LF pairs", ref.worstUs / 1000.0, run.calls,
		       run.worstUs / 1000.0, run.flags);
		if (expectJit == 0 && ref.worstUs > 100000) {
			/* windows only with the JIT; a search that takes 10 slices or more */
			check(run.calls > 2 && run.incomplete > 0, "crlf run %zu: %d calls", k, run.calls);
		}
		mfree(&whole);
		mfree(&sliced);
	}
	if (expectJit == 0) {
		check(worst[1] <= 2 * worst[0] + 10000, "crlf run: worst call %u us over CR LF, %u us over spaces and tabs",
		      worst[1], worst[0]);
	}
	pc_free(h);
	free(subject);
}

/* The strict context (PCRE2MatchContext strict: match limit 100,000, heap
   4,096 KiB, the default slice) on the 16 KiB catastrophic searches, for
   wasm lane 87's threshold (SPEC 6.3, section 10): the worst single call
   of (1) U4's search, which the limit ends, and (2) a multiline variant
   that matches once per line, so that an interpreter (wasm) search is
   sliced; each stopped after 3 INCOMPLETE answers */
static void
testStrict(void)
{
	static const struct { const char *pattern; uint32_t newline; size_t word; int newlines; } cases[] = {
		{ "(\\w+\\s?)*$", 0, 18, 0 }, { "(?m)(\\w+\\s?)*$", PCRE2_NEWLINE_ANYCRLF, 14, 1 }
	};
	size_t n = 16 << 10, i, c;
	char *subject = xmalloc(n + 1);
	uint32_t worst = 0, tl = tOfL(100000), slice = (uint32_t)(WASM ? 20000 : 50000);

	for (c = 0; c < 2; c++) {
		uint32_t ctx[8], info[16], limits[8] = { 100000, 0, 4096, PC_UNSET32, 0, 0, 0, 0 };
		size_t period = cases[c].word + 1 + (size_t)cases[c].newlines;
		pc_text p = bytes(cases[c].pattern), s;
		Matches m = { 0 };
		Run run;
		int64_t h;
		int st;

		for (i = 0; i < n; i++) {
			size_t k = i % period;

			subject[i] = k < cases[c].word ? 'a' : k == cases[c].word ? '!' : '\n';
		}
		s = bytesN(subject, n, 0);
		memcpy(ctx, ctxDefault, sizeof ctx);
		ctx[0] = cases[c].newline;
		ctx[5] = 1;
		h = pc_compile(&p, 0, 0, ctx, info);
		st = findAllW(h, &s, 0, 0, limits, 65535, &m, &run, 3);
		printf("-- strict: /%s/ on 16 KiB of (a x %zu !%s): %d after %d calls (%d INCOMPLETE, %zu matches),"
		       " worst call %.2f ms, flags %#x\n", cases[c].pattern, cases[c].word, cases[c].newlines ? " \\n" : "",
		       st, run.calls, run.incomplete, m.n / 2, run.worstUs / 1000.0, run.flags);
		check(run.worstUs <= slice + 2 * tl + 5000, "strict: /%s/ worst call %u us, slice + 2 T(L) %u",
		      cases[c].pattern, run.worstUs, slice + 2 * tl);
		if (cases[c].newlines && expectJit != 0) {	/* the interpreter takes more than 3 slices */
			check(st == PC_INCOMPLETE && run.incomplete == 3 && m.n > 0, "strict: the multiline search %d %d",
			      st, run.incomplete);
		}
		if (run.worstUs > worst) {
			worst = run.worstUs;
		}
		mfree(&m);
		pc_free(h);
	}
	printf("-- strict: T(100,000) %.2f ms, worst single call %.2f ms -> lane 87 threshold max(200 ms, 1.5 x) ="
	       " %.0f ms\n", tl / 1000.0, worst / 1000.0, worst * 1.5 / 1000.0 > 200 ? worst * 1.5 / 1000.0 : 200.0);
	free(subject);
}

static void
testWindows(Digest *d)
{
	testWindowCases(d);
	testWindowEdges(d);
	testWindowBounds(d);
	testRedos(d);
	testWindowCrlfRun(d);
	if (expectJit != 3) {
		testStrict();
	}
}


/*** Substitution (SPEC 3.9.5) ***/

/* code units as uint32_t, whatever the width */
typedef struct {
	uint32_t *u;
	size_t n;
} Units;

static int
usame(const Units *a, const Units *b)
{
	return a->n == b->n && (a->n == 0 || memcmp(a->u, b->u, a->n * sizeof *a->u) == 0);
}

static const char *
ushow(const Units *a)
{
	static char text[400];
	size_t i, len = 0;

	for (i = 0; i < a->n && len < sizeof text - 12; i++) {
		uint32_t c = a->u[i];

		len += (size_t)(c >= 32 && c < 127 ? sprintf(text + len, "%c", (char)c) : sprintf(text + len, "\\x{%x}", c));
	}
	text[len] = 0;
	return text;
}

/* substAll grows dest to exactly [3] + [5] on OVERFLOW, else to at least
   twice its size */
static int growExact;

/* what a substitution saw besides its result */
typedef struct {
	int calls, overflows, incomplete;
	uint32_t flags;
	uint32_t state[12];
	uint64_t elapsedUs;             /* the sum of the state's [11] over the calls */
	uint32_t incompleteMinUs;       /* the shortest [11] of an INCOMPLETE answer (UINT32_MAX: none) */
} SubRun;

/* a whole substitution as the image drives it: dest starts with `initial`
   units and grows to exactly [3] + [5] on OVERFLOW (what is written is
   kept); state [0] = start, [2] = copyFrom; the result in *out */
static int
substAll(int64_t h, const pc_text *s, const pc_text *r, uint32_t options, const uint32_t limits[8], size_t start,
         size_t copyFrom, size_t initial, Units *out, SubRun *run)
{
	uint32_t in[12] = { 0 }, st[12], pairs;
	int width, mode, status;
	size_t unit, cap = initial, i;
	uint8_t *dest;

	memset(run, 0, sizeof *run);
	run->incompleteMinUs = UINT32_MAX;
	out->u = NULL;
	out->n = 0;
	if (pc_handle_info(h, &width, &mode, &pairs) != 0) {
		return PC_E_NOTFOUND;
	}
	unit = width == 8 ? 1 : 4;
	dest = xmalloc(cap * unit + 1);
	in[0] = (uint32_t)start;
	in[2] = (uint32_t)copyFrom;
	for (;;) {
		memset(st, 0x5A, sizeof st);
		status = pc_substitute(h, s, r, options, limits, dest, cap, in, st);
		run->calls++;
		if (status <= -1000) {
			break;
		}
		memcpy(run->state, st, sizeof st);
		run->flags |= st[8];
		run->elapsedUs += st[11];
		if (status == PC_FULL) {
			size_t want = (size_t)st[3] + st[5];
			uint8_t *bigger;

			run->overflows++;
			check(want > cap, "substitute: OVERFLOW asks for %zu units with %zu", want, cap);
			if (!growExact && want < 2 * cap) {
				want = 2 * cap;
			}
			bigger = xmalloc(want * unit + 1);
			memcpy(bigger, dest, (size_t)st[3] * unit);
			free(dest);
			dest = bigger;
			cap = want;
		} else if (status == PC_INCOMPLETE) {
			run->incomplete++;
			if (st[11] < run->incompleteMinUs) {
				run->incompleteMinUs = st[11];
			}
		} else {
			break;
		}
		memcpy(in, st, sizeof in);
		if (run->calls > 10000000) {
			break;
		}
	}
	if (status == PC_END) {
		out->n = st[3];
		out->u = xmalloc((out->n + 1) * sizeof *out->u);
		for (i = 0; i < out->n; i++) {
			out->u[i] = unit == 1 ? dest[i] : ((uint32_t *)(void *)dest)[i];
		}
	}
	free(dest);
	return status;
}

/* the reference: pcre2_substitute itself (GLOBAL when asked), the code
   compiled as the plugin compiles it, without the JIT; *offset gets the
   offset of a replacement error */
#define REFSUB(W)                                                                                            \
static int                                                                                                   \
refsub##W(const void *pattern, size_t plen, uint32_t options, uint32_t newline, const void *subject,         \
          size_t slen, size_t start, uint32_t subOptions, const void *repl, size_t rlen, Units *out,         \
          size_t *offset)                                                                                    \
{                                                                                                            \
	pcre2_compile_context_##W *cc = pcre2_compile_context_create_##W(NULL);                                  \
	pcre2_code_##W *code;                                                                                    \
	PCRE2_SIZE erroroffset, outlen = 64, i;                                                                  \
	PCRE2_UCHAR##W *buf = NULL;                                                                              \
	int errorcode, rc;                                                                                       \
                                                                                                             \
	out->u = NULL;                                                                                           \
	out->n = 0;                                                                                              \
	pcre2_set_newline_##W(cc, newline ? newline : PCRE2_NEWLINE_LF);                                         \
	code = pcre2_compile_##W((PCRE2_SPTR##W)pattern, plen, options | PCRE2_USE_OFFSET_LIMIT, &errorcode,     \
	                         &erroroffset, cc);                                                              \
	pcre2_compile_context_free_##W(cc);                                                                      \
	if (code == NULL) {                                                                                      \
		return 1000 + errorcode;                                                                             \
	}                                                                                                        \
	for (;;) {                                                                                               \
		PCRE2_SIZE size = outlen;                                                                            \
                                                                                                             \
		buf = xmalloc(size * sizeof *buf);                                                                   \
		rc = pcre2_substitute_##W(code, (PCRE2_SPTR##W)subject, slen, start,                                 \
		                          subOptions | PCRE2_SUBSTITUTE_OVERFLOW_LENGTH, NULL, NULL,                 \
		                          (PCRE2_SPTR##W)repl, rlen, buf, &outlen);                                  \
		if (rc == PCRE2_ERROR_NOMEMORY && outlen != PCRE2_UNSET && outlen > size) {                          \
			free(buf);                                                                                       \
			continue;                                                                                        \
		}                                                                                                    \
		break;                                                                                               \
	}                                                                                                        \
	if (rc >= 0) {                                                                                           \
		out->n = outlen;                                                                                     \
		out->u = xmalloc((outlen + 1) * sizeof *out->u);                                                     \
		for (i = 0; i < outlen; i++) {                                                                       \
			out->u[i] = buf[i];                                                                              \
		}                                                                                                    \
		rc = PC_END;                                                                                         \
	} else {                                                                                                 \
		*offset = outlen;                                                                                    \
	}                                                                                                        \
	free(buf);                                                                                               \
	pcre2_code_free_##W(code);                                                                               \
	return rc;                                                                                               \
}
REFSUB(8)
REFSUB(32)

typedef struct {
	const char *pattern;
	int mode;
	uint32_t options;
	uint32_t newline;
	const char *subject;
	const char *replacement;
	uint32_t subOptions;    /* SUBSTITUTE_* and match options */
	const char *expected;   /* the result, or NULL */
	int expectedStatus;
} SubCase;

#define GLOBAL_ PCRE2_SUBSTITUTE_GLOBAL
static const SubCase subCases[] = {
	{ "(\\d+)-(\\d+)-(\\d+)", 0, 0, 0, "date 2026-12-02", "$3/$2/$1", GLOBAL_, "date 02/12/2026", PC_END },
	{ "x*", 0, 0, 0, "abc", "-", GLOBAL_, "-a-b-c-", PC_END },
	{ "b*", 0, 0, 0, "abc", "-", GLOBAL_, "-a--c-", PC_END },
	{ "", 0, 0, 0, "abc", "-", GLOBAL_, "-a-b-c-", PC_END },
	{ "\\d", 0, 0, 0, "a1b2", "<$0>", GLOBAL_, "a<1>b<2>", PC_END },
	{ "\\d", 0, 0, 0, "a1b2", "<$0>", 0, "a<1>b2", PC_END },
	{ "\\d", 0, 0, 0, "abc", "<$0>", GLOBAL_, "abc", PC_END },
	{ "(?<y>\\d{4})", 0, 0, 0, "y 2026 2027", "${y}!$$", GLOBAL_, "y 2026!$ 2027!$", PC_END },
	{ "(\\w+)", 0, 0, 0, "ab cd", "\\U$1 ${1:-x} ${1:+a:b}", GLOBAL_ | PCRE2_SUBSTITUTE_EXTENDED,
	  "AB AB A CD CD A", PC_END },
	{ "(a)|(b)", 0, 0, 0, "ab", "[$2]", GLOBAL_ | PCRE2_SUBSTITUTE_UNSET_EMPTY, "[][b]", PC_END },
	{ "(a)|(b)", 0, 0, 0, "ab", "[$2]", GLOBAL_, NULL, PCRE2_ERROR_UNSET },
	{ "a", 0, 0, 0, "aa", "$9", GLOBAL_, NULL, PCRE2_ERROR_NOSUBSTRING },
	{ "a", 0, 0, 0, "aa", "${x", GLOBAL_, NULL, PCRE2_ERROR_REPMISSINGBRACE },
	{ "a", 0, 0, 0, "aa", "ab$", GLOBAL_, NULL, PCRE2_ERROR_BADREPLACEMENT },
	{ "a", 0, 0, 0, "aa", "x$x", GLOBAL_ | PCRE2_SUBSTITUTE_UNKNOWN_UNSET | PCRE2_SUBSTITUTE_UNSET_EMPTY, "xx",
	  PC_END },
	{ "a", 0, 0, 0, "aXa", "$1$0", GLOBAL_ | PCRE2_SUBSTITUTE_LITERAL, "$1$0X$1$0", PC_END },
	{ "a*", 0, 0, 0, "baac", "-", GLOBAL_ | PCRE2_NOTEMPTY, "b-c", PC_END },
	{ "(?m)^", 0, 0, PCRE2_NEWLINE_ANYCRLF, "a\r\nb\rc", "> ", GLOBAL_, "> a\r\n> b\r> c", PC_END },
	{ "(?=b)", 0, 0, 0, "abab", "^", GLOBAL_, "a^ba^b", PC_END },
	{ "a\\Kb", 0, 0, 0, "abab", "X", GLOBAL_, "aXaX", PC_END },
	{ "\\w+", 0, PCRE2_UCP, 0, "x\xC9\xE9 \xDF", "<$0>", GLOBAL_, "<x\xC9\xE9> <\xDF>", PC_END },
	{ "(.)", 0, 0, 0, "abc", "$'|", GLOBAL_, "bc|c||", PC_END },
	{ "\\d+", 2, 0, 0, "a12b345", "<$0>", GLOBAL_, "a<12>b<345>", PC_END },
	{ "(?i)\\xe9+", 2, PCRE2_UCP, 0, "x\xC9\xE9y", "[$0]", GLOBAL_, "x[\xC9\xE9]y", PC_END },
	{ "\\w+", 3, PCRE2_UCP, 0, "ab c", "$0$0", GLOBAL_, "abab cc", PC_END },
	{ "\\w+", 1, PCRE2_UCP, 0, "ab \xCE\xBB\xCE\xBC", "[$0]", GLOBAL_, "[ab] [\xCE\xBB\xCE\xBC]", PC_END },
	{ "\\w+", 1, PCRE2_UCP, 0, "ab", "x\xFF", GLOBAL_, NULL, PCRE2_ERROR_UTF8_ERR21 },
	{ "\\w+", 1, PCRE2_UCP, 0, "ab", "ok\xCE", GLOBAL_, NULL, PCRE2_ERROR_UTF8_ERR1 }
};

static void
testSubstituteCases(Digest *d)
{
	size_t c;

	for (c = 0; c < sizeof subCases / sizeof subCases[0]; c++) {
		const SubCase *k = &subCases[c];
		int wide = k->mode >= 2, utf = k->mode == 1 || k->mode == 3, status, refStatus;
		uint32_t pw[256], sw[256], rw[256], ctx[8], info[16], limits[8], forced;
		size_t plen, slen, rlen, size, refOffset = 0;
		const void *pu = caseUnits(k->pattern, wide, pw, &plen), *su = caseUnits(k->subject, wide, sw, &slen);
		const void *ru = caseUnits(k->replacement, wide, rw, &rlen);
		pc_text p = wide ? wideN(pw, plen) : bytesN(pu, plen, 0), s = wide ? wideN(sw, slen) : bytesN(su, slen, 0);
		pc_text r = bytesN(k->replacement, rlen, 0);
		uint32_t refOptions = k->options | PCRE2_NEVER_BACKSLASH_C | (utf ? PCRE2_UTF : PCRE2_NEVER_UTF);
		Units got = { 0 }, ref = { 0 };
		SubRun run;
		int64_t h;

		s.isByteArray = k->mode == 1;
		r.isByteArray = k->mode == 1;
		memcpy(ctx, ctxDefault, sizeof ctx);
		ctx[0] = k->newline;
		ctx[5] = 1;
		h = pc_compile(&p, k->mode, k->options, ctx, info);
		if (!isHandle(h)) {
			check(0, "substitute %zu: /%s/ does not compile: %lld", c, k->pattern, (long long)h);
			continue;
		}
		refStatus = wide ? refsub32(pu, plen, refOptions, k->newline, su, slen, 0, k->subOptions, ru, rlen, &ref,
		                            &refOffset)
		                 : refsub8(pu, plen, refOptions, k->newline, su, slen, 0, k->subOptions, k->replacement, rlen,
		                           &ref, &refOffset);
		/* a byte replacement for a 32-bit code is widened by the engine */
		status = substAll(h, &s, &r, k->subOptions, limitsDefault, 0, 0, 1024, &got, &run);
		check(status == refStatus && status == k->expectedStatus && usame(&got, &ref),
		      "substitute %zu: /%s/ -> %d '%s', reference %d '%s', want %d", c, k->pattern, status, ushow(&got),
		      refStatus, ushow(&ref), k->expectedStatus);
		if (k->expected != NULL) {
			Units want;
			uint32_t ww[256];
			size_t wl;
			const void *wu = caseUnits(k->expected, 1, ww, &wl);

			want.u = (uint32_t *)(uintptr_t)wu;
			want.n = wl;
			check(usame(&got, &want), "substitute %zu: /%s/ gives '%s'", c, k->pattern, ushow(&got));
		}
		if (status < 0 && refOffset != PCRE2_UNSET && status != PCRE2_ERROR_UNSET && status != PCRE2_ERROR_NOSUBSTRING) {
			check(run.state[6] == refOffset, "substitute %zu: replacement error at %u, reference %zu", c,
			      run.state[6], refOffset);
		}
		if (status <= PCRE2_ERROR_UTF8_ERR1 && status >= PCRE2_ERROR_UTF8_ERR21) {
			check(run.state[6] == (k->replacement[0] == 'x' ? 1u : 2u), "substitute %zu: UTF error at %u", c,
			      run.state[6]);
		}
		dput(d, status);
		dput(d, (int64_t)got.n);
		dput(d, (int64_t)run.state[6]);
		{
			size_t i;

			for (i = 0; i < got.n; i++) {
				dput(d, got.u[i]);
			}
		}
		/* OVERFLOW at every destination size from 0 to the result's */
		growExact = 1;
		for (size = 0; status == PC_END && size <= got.n; size++) {
			Units part;

			status = substAll(h, &s, &r, k->subOptions, limitsDefault, 0, 0, size, &part, &run);
			check(status == PC_END && usame(&part, &got) && (size == got.n || run.overflows > 0),
			      "substitute %zu: dest %zu: %d '%s', %d overflows", c, size, status, ushow(&part), run.overflows);
			free(part.u);
		}
		growExact = 0;
		/* forced windows and slices give the same result */
		for (forced = 1; forced <= 3; forced += 2) {
			Units part;
			int st;

			memcpy(limits, limitsDefault, sizeof limits);
			pc_test_force_window(forced);
			st = substAll(h, &s, &r, k->subOptions, limits, 0, 0, 2, &part, &run);
			pc_test_force_window(0);
			check(st == status && usame(&part, &got), "substitute %zu: W %u: %d '%s'", c, forced, st, ushow(&part));
			free(part.u);
		}
		/* from offset 1: the prefix kept ([2] = 0) or not ([2] = 1) */
		if (slen > 1 && status == PC_END && !utf) {
			Units part, refPart = { 0 };
			int st, rs;

			rs = wide ? refsub32(pu, plen, refOptions, k->newline, su, slen, 1, k->subOptions, ru, rlen, &refPart,
			                     &refOffset)
			          : refsub8(pu, plen, refOptions, k->newline, su, slen, 1, k->subOptions, k->replacement, rlen,
			                    &refPart, &refOffset);
			st = substAll(h, &s, &r, k->subOptions, limitsDefault, 1, 0, 0, &part, &run);
			check(st == rs && usame(&part, &refPart), "substitute %zu: from 1 with the prefix: '%s', reference '%s'",
			      c, ushow(&part), ushow(&refPart));
			free(part.u);
			st = substAll(h, &s, &r, k->subOptions, limitsDefault, 1, 1, 0, &part, &run);
			check(st == rs && refPart.n >= 1 && part.n == refPart.n - 1
			      && (part.n == 0 || memcmp(part.u, refPart.u + 1, part.n * sizeof *part.u) == 0),
			      "substitute %zu: from 1 without the prefix: '%s'", c, ushow(&part));
			free(part.u);
			free(refPart.u);
		}
		free(got.u);
		free(ref.u);
		pc_free(h);
	}
}

static void
testSubstituteSpecific(Digest *d)
{
	uint32_t info[16], limits[8], in[12], out[12], dest[16];
	pc_text p, s, r;
	Units got, ref;
	SubRun run;
	size_t refOffset;
	int64_t h;
	int status;

	/* a long subject with 1 ms slices: INCOMPLETE answers, the same result */
	{
		size_t n = WASM ? (size_t)256 << 10 : (size_t)1 << 20, i;
		char *digits = xmalloc(n + 1);

		for (i = 0; i < n; i++) {
			digits[i] = (char)(i % 3 == 2 ? '-' : '0' + i % 10);
		}
		digits[n] = 0;
		p = bytes("\\d+");
		h = comp(&p, 0, 0, 1, info);
		s = bytesN(digits, n, 0);
		r = bytes("<$0>");
		memcpy(limits, limitsDefault, sizeof limits);
		limits[3] = 1;
		status = substAll(h, &s, &r, PCRE2_SUBSTITUTE_GLOBAL, limits, 0, 0, 4096, &got, &run);
		refsub8("\\d+", 3, PCRE2_NEVER_BACKSLASH_C | PCRE2_NEVER_UTF, 0, digits, n, 0, PCRE2_SUBSTITUTE_GLOBAL, "<$0>",
		        4, &ref, &refOffset);
		check(status == PC_END && usame(&got, &ref) && run.incomplete > 0 && run.state[4] == (n + 2) / 3,
		      "substitute: 1 ms slices: %d, %d INCOMPLETE, %d OVERFLOW, %u substitutions", status, run.incomplete,
		      run.overflows, run.state[4]);
		/* the state's [11]: the elapsed microseconds of each call, on the
		   clock of the slices, so an INCOMPLETE call lasted its slice */
		check(run.incompleteMinUs >= 1000 && run.elapsedUs >= (uint64_t)run.incomplete * 1000,
		      "substitute: 1 ms slices: the shortest INCOMPLETE call says %u us, %llu us in all", run.incompleteMinUs,
		      (unsigned long long)run.elapsedUs);
		printf("-- substitute: \\d+ over %zu units with 1 ms slices: %d calls, %d INCOMPLETE, %d OVERFLOW,"
		       " %llu us in the calls\n", n, run.calls, run.incomplete, run.overflows,
		       (unsigned long long)run.elapsedUs);
		dput(d, status);
		free(got.u);
		free(ref.u);
		free(digits);
		/* the state is checked before anything is written */
		s = bytes("a1b2");
		{
			static const struct { int slot; uint32_t value; } bad[] = {
				{ 0, 5 }, { 2, 3 }, { 3, 17 }, { 1, 1 }, { 9, 2 }, { 10, 2 }, { 4, 6 }, { 7, 65537 }
			};
			size_t b;

			for (b = 0; b < sizeof bad / sizeof bad[0]; b++) {
				memset(in, 0, sizeof in);
				in[0] = in[2] = 1;
				in[bad[b].slot] = bad[b].value;
				memset(out, 0x5A, sizeof out);
				memset(dest, 0x5A, sizeof dest);
				status = pc_substitute(h, &s, &r, PCRE2_SUBSTITUTE_GLOBAL, limitsDefault, dest, 16, in, out);
				check(status == PC_E_RANGE && out[0] == 0x5A5A5A5Au && dest[0] == 0x5A5A5A5Au,
				      "substitute: state [%d] = %u answers %d", bad[b].slot, bad[b].value, status);
			}
			memset(in, 0, sizeof in);
			check(pc_substitute(h, &s, &r, PCRE2_SUBSTITUTE_MATCHED, limitsDefault, dest, 16, in, out) == PC_E_OPTION,
			      "substitute: MATCHED refused");
			check(pc_substitute(h, &s, &r, PCRE2_SUBSTITUTE_REPLACEMENT_ONLY, limitsDefault, dest, 16, in, out)
			      == PC_E_OPTION, "substitute: REPLACEMENT_ONLY refused");
			check(pc_substitute(h, &s, &r, PCRE2_SUBSTITUTE_OVERFLOW_LENGTH, limitsDefault, dest, 16, in, out)
			      == PC_E_OPTION, "substitute: OVERFLOW_LENGTH refused");
			check(pc_substitute(h, &s, &r, PCRE2_PARTIAL_HARD, limitsDefault, dest, 16, in, out) == PC_E_OPTION,
			      "substitute: PARTIAL_HARD refused");
			{
				uint32_t w[4];
				pc_text wr = wideOf("x", w);

				check(pc_substitute(h, &s, &wr, 0, limitsDefault, dest, 16, in, out) == PC_E_KIND,
				      "substitute: a words replacement for an 8-bit code");
			}
			check(pc_substitute(h, &s, &r, 0, limitsDefault, NULL, 3, in, out) == PC_E_KIND,
			      "substitute: no destination");
			/* 0, 1 accepted for the reserved resume flag */
			in[10] = 1;
			status = pc_substitute(h, &s, &r, PCRE2_SUBSTITUTE_GLOBAL, limitsDefault, dest, 16, in, out);
			check(status == PC_END && out[3] == 8 && out[10] == 0 && out[9] == 1 && out[4] == 2,
			      "substitute: one call into 16 bytes: %d, [3] %u, [4] %u", status, out[3], out[4]);
			check(memcmp(dest, "a<1>b<2>", 8) == 0, "substitute: a<1>b<2>");
			/* an END state given again: nothing more */
			memcpy(in, out, sizeof in);
			status = pc_substitute(h, &s, &r, PCRE2_SUBSTITUTE_GLOBAL, limitsDefault, dest, 16, in, out);
			check(status == PC_END && out[3] == 8 && out[4] == 2, "substitute: the final state again: %d %u", status,
			      out[3]);
		}
		pc_free(h);
		check(pc_substitute(h, &s, &r, 0, limitsDefault, dest, 16, in, out) == PC_E_NOTFOUND,
		      "substitute: a freed handle");
	}
	/* a ByteString subject and replacement for a 32-bit code: widened */
	{
		uint32_t w[8];

		p = wideOf("\xE9+", w);
		h = comp(&p, 2, PCRE2_UCP | PCRE2_CASELESS, 1, info);
		s = bytes("a\xC9\xE9" "b\xE9");
		r = bytes("[$0]");
		status = substAll(h, &s, &r, PCRE2_SUBSTITUTE_GLOBAL, limitsDefault, 0, 0, 0, &got, &run);
		check(status == PC_END && got.n == 9 && got.u[1] == '[' && got.u[2] == 0xC9 && (run.flags & PC_H_WIDENED),
		      "substitute: widened: %d '%s' flags %#x", status, ushow(&got), run.flags);
		free(got.u);
		pc_free(h);
	}
	/* after the JIT stack fallback (a 32 KiB JIT stack maximum) */
	{
		size_t n = 20000, i;
		char *subject = xmalloc(n + 8);
		pc_text sub;

		for (i = 0; i < n; i++) {
			subject[i] = 'a';
		}
		memcpy(subject + n, "cxaabc", 7);
		p = bytes("((a)|b)*c");
		h = comp(&p, 0, 0, 1, info);
		sub = bytesN(subject, n + 6, 0);
		r = bytes("<$2>");
		memcpy(limits, limitsDefault, sizeof limits);
		limits[4] = 32;
		status = substAll(h, &sub, &r, PCRE2_SUBSTITUTE_GLOBAL, limits, 0, 0, 16, &got, &run);
		refsub8("((a)|b)*c", 9, PCRE2_NEVER_BACKSLASH_C | PCRE2_NEVER_UTF, 0, subject, n + 6, 0,
		        PCRE2_SUBSTITUTE_GLOBAL, "<$2>", 4, &ref, &refOffset);
		check(status == PC_END && usame(&got, &ref) && strcmp(ushow(&got), "<a>x<a>") == 0,
		      "substitute: after the fallback: %d '%s' flags %#x", status, ushow(&got), run.flags);
		if (expectJit == 0) {
			check((run.flags & PC_H_FALLBACK) != 0, "substitute: the JIT stack fallback happened: %#x", run.flags);
		}
		free(got.u);
		free(ref.u);
		pc_free(h);
		free(subject);
	}
	/* UTF-32 (mode 3): a surrogate in the replacement */
	{
		uint32_t pwu[4], sw[4], rw[3] = { 'x', 0xD800, 'y' };
		pc_text wr = wideN(rw, 3);

		p = wideOf("b", pwu);
		h = comp(&p, 3, 0, 1, info);
		s = wideOf("abc", sw);
		status = substAll(h, &s, &wr, PCRE2_SUBSTITUTE_GLOBAL, limitsDefault, 0, 0, 0, &got, &run);
		check(status == PCRE2_ERROR_UTF32_ERR1 && run.state[6] == 1, "substitute: a surrogate in a UTF-32"
		      " replacement: %d at %u", status, run.state[6]);
		pc_free(h);
	}
}

/* PCRE2 10.49 reads outside a UTF-8 subject with newline ANY or ANYCRLF and
   a multiline ^ (found by the fuzz lane, WP6): before the first byte when
   the subject starts with continuation bytes, past the end when its last
   character is cut, with or without MATCH_INVALID_UTF (PCRE2 checks only
   from the start offset, and ^ reads the character before it).  The engine
   matches such subjects in a guarded copy (pcEngine.c, needsGuard); each
   subject here is a heap block of its exact size, so engine-asan reports
   any read outside it.  The answers stay out of the digest (the JIT and
   the interpreter differ on MATCH_INVALID_UTF, WP4). */
static void
testGuard(void)
{
	static const struct { const char *s; size_t n; } subjects[] = {
		{ "\x80\x80X\n", 4 }, { "\x80\x80\nX", 4 }, { "\x80\x80\x41\x0aX", 5 }, { "A\nX\xfc", 4 },
		{ "\0\0\0\0\0\0\x01\0Y\xff\xff\xff\xfc\x17U", 15 }, { "X\n\xe2\x82", 4 }, { "\xbfX\r\nX\xf0\x9f", 7 },
		{ "\xb4", 1 }, { "\x80\x80X\r\nX", 6 }
	};
	static const uint32_t newlines[] = { PCRE2_NEWLINE_ANYCRLF, PCRE2_NEWLINE_ANY, PCRE2_NEWLINE_LF };
	uint32_t info[16], ctx[8], hdr[12];
	size_t i, k, invalid;

	for (k = 0; k < 2 * sizeof newlines / sizeof newlines[0]; k++) {
		pc_text p = bytes("^X|\\R");
		int64_t h;

		memcpy(ctx, ctxDefault, sizeof ctx);
		invalid = k % 2;
		ctx[0] = newlines[k / 2];
		ctx[5] = 1;
		h = pc_compile(&p, 1, PCRE2_MULTILINE | (invalid ? PCRE2_MATCH_INVALID_UTF : 0), ctx, info);
		check(isHandle(h), "guard: compile %lld", (long long)h);
		for (i = 0; i < sizeof subjects / sizeof subjects[0]; i++) {
			uint8_t *copy = xmalloc(subjects[i].n);
			pc_text s, r = bytes("-");
			Matches m = { 0 };
			Units out;
			SubRun run;
			int status, start;

			memcpy(copy, subjects[i].s, subjects[i].n);
			s = bytesN(copy, subjects[i].n, 1);
			for (start = 0; start <= (int)subjects[i].n; start++) {
				status = scanOnce(h, &s, (size_t)start, 0, limitsDefault, 4, hdr, NULL);
				/* without MATCH_INVALID_UTF: a UTF error (-3..-22, -36) or
				   an answer; with it: an answer */
				check(status >= 0 || (!invalid && status <= PCRE2_ERROR_UTF8_ERR1
				                      && status >= PCRE2_ERROR_BADUTFOFFSET),
				      "guard: scan %zu from %d: %d", i, start, status);
				if (!invalid && start > 0) {
					status = substAll(h, &s, &r, PCRE2_SUBSTITUTE_GLOBAL, limitsDefault, (size_t)start,
					                  (size_t)start, 1, &out, &run);
					check(status >= 0 || (status <= PCRE2_ERROR_UTF8_ERR1 && status >= PCRE2_ERROR_BADUTFOFFSET),
					      "guard: substitute %zu from %d: %d", i, start, status);
					free(out.u);
				}
			}
			if (invalid) {
				status = findAll(h, &s, 0, 0, limitsDefault, 1, &m, NULL, NULL);
				check(status == PC_END, "guard: find-all %zu: %d", i, status);
				mfree(&m);
				status = substAll(h, &s, &r, PCRE2_SUBSTITUTE_GLOBAL, limitsDefault, 0, 0, 1, &out, &run);
				check(status == PC_END, "guard: substitute %zu: %d", i, status);
				free(out.u);
			}
			free(copy);
		}
		pc_free(h);
	}
}

/* NOTEMPTY_ATSTART in the substitute options applies at the operation's
   start only (c-engine-4): b* on "abc" with GLOBAL | NOTEMPTY_ATSTART is
   "a--c-" whatever the destination's size and the slices (it was "a-c-"
   when an OVERFLOW resumed on the empty match at 2) */
static void
testSubstituteNotEmptyAtStart(Digest *d)
{
	uint32_t info[16], limits[8];
	pc_text p = bytes("b*"), s = bytes("abc"), r = bytes("-");
	int64_t h = comp(&p, 0, 0, 1, info);
	int saved = growExact, status;
	size_t initial;

	growExact = 1;
	for (initial = 0; initial <= 8; initial++) {
		Units got;
		SubRun run;

		memcpy(limits, limitsDefault, sizeof limits);
		status = substAll(h, &s, &r, PCRE2_SUBSTITUTE_GLOBAL | PCRE2_NOTEMPTY_ATSTART, limits, 0, 0, initial, &got,
		                  &run);
		check(status == PC_END && got.n == 5 && got.u[0] == 'a' && got.u[1] == '-' && got.u[2] == '-'
		      && got.u[3] == 'c' && got.u[4] == '-',
		      "substitute: NOTEMPTY_ATSTART from a %zu-unit destination: %d %s (%d calls)", initial, status,
		      status == PC_END ? ushow(&got) : "", run.calls);
		dput(d, status);
		free(got.u);
	}
	growExact = saved;
	pc_free(h);
}

/* only the codes that can call _pcre2_was_newline_8 (newline ANY or
   ANYCRLF and a '^', MATCH_LINE or STARTLINE) match a cut mode-1 subject
   in a guarded copy (c-engine-2: every mode-1 code did, a full copy per
   call); seen through the copy's tracked allocation, refused here */
static void
testGuardScope(void)
{
	static const struct { const char *pattern; uint32_t options, newline, extra; int guarded; } cases[] = {
		{ "\\w+", PCRE2_UCP | PCRE2_MATCH_INVALID_UTF, PCRE2_NEWLINE_ANYCRLF, 0, 0 },
		{ "\\w+", PCRE2_UCP, PCRE2_NEWLINE_ANYCRLF, 0, 0 },
		{ "(?m)^\\w", 0, PCRE2_NEWLINE_LF, 0, 0 },
		{ "(?m)^\\w", 0, PCRE2_NEWLINE_CRLF, 0, 0 },
		{ "(*LF)(?m)^\\w", 0, PCRE2_NEWLINE_ANYCRLF, 0, 0 },
		{ "(?m)^\\w", 0, PCRE2_NEWLINE_ANYCRLF, 0, 1 },
		{ "^\\w", PCRE2_MULTILINE | PCRE2_MATCH_INVALID_UTF, PCRE2_NEWLINE_ANY, 0, 1 },
		{ "(*ANYCRLF)(?m)^\\w", 0, PCRE2_NEWLINE_LF, 0, 1 },
		{ "\\w", PCRE2_MULTILINE, PCRE2_NEWLINE_ANYCRLF, PCRE2_EXTRA_MATCH_LINE, 1 },
		{ ".*b", 0, PCRE2_NEWLINE_ANYCRLF, 0, 1 },
		{ "[^\\n]b", 0, PCRE2_NEWLINE_ANY, 0, 1 }
	};
	static const uint8_t valid[] = "a\nb", cut[] = "a\nb\xCE";
	size_t c;

	for (c = 0; c < sizeof cases / sizeof cases[0]; c++) {
		pc_text p = bytes(cases[c].pattern), s;
		uint32_t ctx[8], info[16], hdr[12];
		int64_t h;
		int warm, status;

		memcpy(ctx, ctxDefault, sizeof ctx);
		ctx[0] = cases[c].newline;
		ctx[4] = cases[c].extra;
		ctx[5] = 1;
		h = pc_compile(&p, 1, cases[c].options, ctx, info);
		if (!isHandle(h)) {
			check(0, "guard scope %zu: /%s/ does not compile: %lld", c, cases[c].pattern, (long long)h);
			continue;
		}
		s = bytesN(valid, 3, 1);
		warm = scanOnce(h, &s, 0, 0, limitsDefault, 4, hdr, NULL);	/* the match data and frames exist */
		s = bytesN(cut, 4, 1);
		pc_test_refuse_allocations(1);
		status = scanOnce(h, &s, 0, 0, limitsDefault, 4, hdr, NULL);
		pc_test_refuse_allocations(0);
		check(warm >= 0 && (status == PCRE2_ERROR_NOMEMORY) == cases[c].guarded,
		      "guard scope %zu: /%s/ newline %u: %d then %d, guarded %d", c, cases[c].pattern, cases[c].newline,
		      warm, status, cases[c].guarded);
		pc_free(h);
	}
}

static void
testSubstitute(Digest *d)
{
	uint64_t before[PC_STAT_SLOTS], after[PC_STAT_SLOTS];

	pc_stats(before);
	testSubstituteCases(d);
	testSubstituteSpecific(d);
	testGuard();
	testGuardScope();
	testSubstituteNotEmptyAtStart(d);
	pc_stats(after);
	check(after[19] == 0, "substitute: %llu plugin bugs (-56, -71..-74 or an internal check)",
	      (unsigned long long)after[19]);
}


/*** Stack of a compile and a JIT compile nested to the cap (SPEC 3.7) ***/

static size_t stackUsed;

static void
compileNested(void)
{
	static const char *const opens[] = { "(", "(?:", "(?=", "(?<n" , "(?>", "(a|" };
	uint32_t info[16], ctx[8];
	pc_info_t pi;
	size_t i;

	pc_info(&pi);
	memcpy(ctx, ctxDefault, sizeof ctx);
	ctx[3] = (uint32_t)pi.parensCap;
	ctx[5] = 1;
	for (i = 0; i < sizeof opens / sizeof opens[0]; i++) {
		char *s;
		pc_text p;
		int64_t h;

		if (strcmp(opens[i], "(?<n") == 0) {
			size_t k, n = (size_t)pi.parensCap, len = 0;

			s = xmalloc(n * 16 + 2);
			for (k = 0; k < n; k++) {
				len += (size_t)sprintf(s + len, "(?<n%zu>", k);
			}
			s[len++] = 'a';
			for (k = 0; k < n; k++) {
				s[len++] = ')';
			}
			s[len] = 0;
		} else {
			s = nested(opens[i], (size_t)pi.parensCap);
		}
		p = bytes(s);
		h = pc_compile(&p, 0, PCRE2_UCP, ctx, info);
		check(isHandle(h) || (ASAN && h == 133), "stack: nested %s x %llu answers %lld", opens[i],
		      (unsigned long long)pi.parensCap, (long long)h);
		pc_free(h);
		h = pc_compile(&p, 2, PCRE2_UCP, ctx, info);
		check(isHandle(h) || (ASAN && h == 133), "stack: nested %s x %llu (32-bit) answers %lld", opens[i],
		      (unsigned long long)pi.parensCap, (long long)h);
		pc_free(h);
		free(s);
	}
}

#define PAINT 0xA5

#if WASM
static void
measureStack(void)
{
	uintptr_t end = emscripten_stack_get_end(), current = emscripten_stack_get_current();
	uintptr_t low = end + 256, high = current - 4096, a;

	memset((void *)low, PAINT, high - low);
	compileNested();
	for (a = low; a < high && *(volatile unsigned char *)a == PAINT; a++) {
	}
	stackUsed = current - a;
}
#else
static void *
nestedThread(void *arg)
{
	(void)arg;
	compileNested();
	return NULL;
}

static void
measureStack(void)
{
	size_t size = (size_t)16 << 20, i;
	void *memory = NULL;
	unsigned char *stack;
	pthread_attr_t attr;
	pthread_t thread;

	if (posix_memalign(&memory, 4096, size) != 0) {
		check(0, "stack: no memory");
		return;
	}
	stack = memory;
	memset(stack, PAINT, size);
	pthread_attr_init(&attr);
	pthread_attr_setstack(&attr, stack, size);
	if (pthread_create(&thread, &attr, nestedThread, NULL) != 0) {
		check(0, "stack: no thread");
		return;
	}
	pthread_join(thread, NULL);
	pthread_attr_destroy(&attr);
	for (i = 0; i < size && stack[i] == PAINT; i++) {
	}
	stackUsed = size - i;
	free(stack);
}
#endif

static void
testStack(int measure)
{
	pc_info_t pi;

	pc_info(&pi);
	if (!measure || ASAN) {
		compileNested();
		return;
	}
	measureStack();
	printf("-- stack: compile + JIT compile nested to the cap (%llu): %zu bytes (guard %llu KiB)\n",
	       (unsigned long long)pi.parensCap, stackUsed, (unsigned long long)pi.stackGuardKiB);
	check(stackUsed > 1024 && stackUsed <= (size_t)(pi.stackGuardKiB << 10) / 2,
	      "stack: %zu bytes is more than half the guard (%llu KiB): lower PC_PARENS_CAP", stackUsed,
	      (unsigned long long)pi.stackGuardKiB);
}


/*** Callouts (Phase 2 SPEC 4.5, WP-D6) ***/

#define CO_MAX 256

/* What the callout function saw, and what it answers */
typedef struct {
	int n;
	uint32_t number[CO_MAX], captureTop[CO_MAX], captureLast[CO_MAX], flags[CO_MAX];
	size_t position[CO_MAX], startMatch[CO_MAX], patternPosition[CO_MAX], nextItemLength[CO_MAX];
	size_t ovector[CO_MAX][6];
	char string[CO_MAX][16], mark[CO_MAX][16];
	int answerAt, answer;        /* the answer-th call (1-based) answers answer, every other 0 */
	int64_t nested;              /* a code to scan inside the callout (0: none) */
	int nestedStatus;
	uint32_t nestedCount;
} Trace;

static void
textInto(char *dst, const void *units, size_t n, int wide)
{
	size_t i;

	for (i = 0; i < n && i < 15; i++) {
		dst[i] = wide ? (char)((const uint32_t *)units)[i] : ((const char *)units)[i];
	}
	dst[i] = 0;
}

static int
traceCallout(void *ctx, const pc_callout *c)
{
	Trace *t = ctx;
	int k = t->n;

	if (k < CO_MAX) {
		uint32_t i;

		t->number[k] = c->number;
		t->position[k] = c->position;
		t->startMatch[k] = c->startMatch;
		t->captureTop[k] = c->captureTop;
		t->captureLast[k] = c->captureLast;
		t->patternPosition[k] = c->patternPosition;
		t->nextItemLength[k] = c->nextItemLength;
		t->flags[k] = c->flags;
		for (i = 0; i < 6; i++) {
			t->ovector[k][i] = i < 2 * c->captureTop ? c->ovector[i] : (size_t)-2;
		}
		t->string[k][0] = t->mark[k][0] = 0;
		if (c->string != NULL) {
			textInto(t->string[k], c->string, c->stringLength, c->wide);
		}
		if (c->mark != NULL) {
			textInto(t->mark[k], c->mark, c->markLength, c->wide);
		}
	}
	t->n++;
	if (t->nested != 0) {
		/* a scan of the engine inside the callout: its own state */
		uint32_t hdr[12];
		Matches m;

		memset(&m, 0, sizeof m);
		t->nestedStatus = scanOnce(t->nested, &(pc_text){ "x1x2", 4, 0, 0, 0 }, 0, 0, limitsDefault, 16, hdr, &m);
		t->nestedCount = hdr[0];
		mfree(&m);
	}
	return t->n == t->answerAt ? t->answer : 0;
}

/* every match of h in s through pc_scan_callouts, max per call; the status */
static int
calloutScan(int64_t h, const pc_text *s, uint32_t noJit, uint32_t max, Trace *t, Matches *into)
{
	uint32_t limits[8] = { 0, 0, 0, 0, 0, 0, 0, 0 }, headerIn[12] = { 0 }, pairs = 1;
	uint32_t *buf;
	size_t start = 0, units;
	int width, mode, status;

	limits[5] = noJit ? PC_L_NOJIT : 0;
	if (pc_handle_info(h, &width, &mode, &pairs) != 0) {
		return PC_E_NOTFOUND;
	}
	units = 12 + (size_t)max * 2 * pairs;
	buf = xmalloc(units * sizeof *buf);
	for (;;) {
		uint32_t i;

		status = pc_scan_callouts(h, s, start, headerIn[2], limits, max, headerIn, buf, units, traceCallout, t);
		if (status < 0 && status > -1000 && into != NULL) {
			/* (the matches before the error are delivered) */
		}
		if (status <= -1000) {
			break;
		}
		for (i = 0; into != NULL && i < buf[0]; i++) {
			mput(into, buf + 12 + (size_t)i * 2 * pairs, pairs);
		}
		check(!(buf[4] & PC_H_WINDOWS), "callouts: never windowed");
		if (status != PC_FULL && status != PC_INCOMPLETE) {
			break;
		}
		start = buf[1];
		headerIn[2] = buf[2];
	}
	free(buf);
	return status;
}

static int64_t
calloutCode(const char *pattern, int mode, uint32_t options)
{
	uint32_t info[16], w[64];
	pc_text p = mode >= 2 ? wideOf(pattern, w) : bytes(pattern);
	int64_t h = comp(&p, mode, options, 1, info);

	check(isHandle(h), "callouts: %s compiles (%lld)", pattern, (long long)h);
	return h;
}

static void
testCallouts(void)
{
	Trace t, u;
	Matches m;
	int64_t h, inner;
	int status, mode, k;
	uint32_t w[64];
	size_t i;

	/* a numbered callout at the end of each word */
	for (mode = 0; mode < 4; mode++) {
		pc_text s = mode >= 2 ? wideOf("ab cd", w) : bytes("ab cd");

		h = calloutCode("\\w+(?C1)", mode, 0);
		memset(&t, 0, sizeof t);
		memset(&m, 0, sizeof m);
		status = calloutScan(h, &s, 0, 16, &t, &m);
		check(status == PC_END && m.n == 4 && m.u[0] == 0 && m.u[1] == 2 && m.u[2] == 3 && m.u[3] == 5,
		      "callouts mode %d: \\w+(?C1) finds ab and cd (%d, %zu)", mode, status, m.n);
		check(t.n == 2 && t.number[0] == 1 && t.startMatch[0] == 0 && t.position[0] == 2 && t.startMatch[1] == 3
		      && t.position[1] == 5 && t.string[0][0] == 0 && t.captureTop[0] == 1,
		      "callouts mode %d: two callouts, number 1, at 2 and 5 (%d)", mode, t.n);
		/* the same sequence by the interpreter */
		memset(&u, 0, sizeof u);
		status = calloutScan(h, &s, 1, 16, &u, NULL);
		check(status == PC_END && u.n == t.n && memcmp(u.position, t.position, sizeof t.position) == 0
		      && memcmp(u.startMatch, t.startMatch, sizeof t.startMatch) == 0,
		      "callouts mode %d: the interpreter gives the JIT's sequence", mode);
		mfree(&m);
		pc_free(h);
	}
	/* > 0: fail here; no match starts at 0, the next start goes on */
	h = calloutCode("\\w(?C1)", 0, 0);
	memset(&t, 0, sizeof t);
	t.answerAt = 1;
	t.answer = 1;
	memset(&m, 0, sizeof m);
	status = calloutScan(h, &(pc_text){ "abc", 3, 0, 0, 0 }, 0, 16, &t, &m);
	check(status == PC_END && m.n == 4 && m.u[0] == 1 && m.u[1] == 2 && m.u[2] == 2 && t.n == 3 && t.position[1] == 2,
	      "callouts: answer 1 fails the match at 0 (%d, %zu, %d callouts)", status, m.n, t.n);
	mfree(&m);
	pc_free(h);
	h = calloutCode("\\w+(?C1)", 0, 0);
	/* < 0: the scan ends with that code; the matches before it are kept */
	memset(&t, 0, sizeof t);
	t.answerAt = 2;
	t.answer = PC_ERROR_CALLOUT;
	memset(&m, 0, sizeof m);
	status = calloutScan(h, &(pc_text){ "ab cd ef", 8, 0, 0, 0 }, 0, 16, &t, &m);
	check(status == PC_ERROR_CALLOUT && t.n == 2, "callouts: -37 ends the scan (%d)", status);
	mfree(&m);
	/* every match by the JIT and by the interpreter, with a match per call */
	memset(&t, 0, sizeof t);
	memset(&u, 0, sizeof u);
	status = calloutScan(h, &(pc_text){ "a bb ccc dddd", 13, 0, 0, 0 }, 0, 1, &t, NULL);
	k = calloutScan(h, &(pc_text){ "a bb ccc dddd", 13, 0, 0, 0 }, 1, 1, &u, NULL);
	check(status == PC_END && k == PC_END && t.n == 4 && u.n == 4 && memcmp(t.position, u.position, sizeof t.position) == 0,
	      "callouts: one match per call, JIT and interpreter alike (%d %d)", t.n, u.n);
	pc_free(h);
	/* a string callout, captures, a mark */
	h = calloutCode("(*MARK:mk)(a)(b)(?C\"tag\")c", 0, 0);
	memset(&t, 0, sizeof t);
	status = calloutScan(h, &(pc_text){ "xabc", 4, 0, 0, 0 }, 0, 16, &t, NULL);
	check(status == PC_END && t.n == 1 && t.number[0] == 0 && strcmp(t.string[0], "tag") == 0 && t.captureTop[0] == 3
	      && t.captureLast[0] == 2 && t.ovector[0][2] == 1 && t.ovector[0][3] == 2 && t.ovector[0][4] == 2
	      && t.ovector[0][5] == 3 && strcmp(t.mark[0], "mk") == 0 && t.position[0] == 3,
	      "callouts: string \"tag\", captures 1-2 and 2-3, mark mk (%d %d '%s' '%s')", status, t.n, t.string[0], t.mark[0]);
	pc_free(h);
	/* automatic callouts: one before each item, number 255 */
	h = calloutCode("ab", 0, PCRE2_AUTO_CALLOUT);
	memset(&t, 0, sizeof t);
	status = calloutScan(h, &(pc_text){ "ab", 2, 0, 0, 0 }, 0, 16, &t, NULL);
	check(status == PC_END && t.n == 3 && t.number[0] == 255 && t.patternPosition[0] == 0 && t.patternPosition[1] == 1
	      && t.patternPosition[2] == 2 && t.nextItemLength[2] == 0, "callouts: AUTO_CALLOUT before a, b and the end (%d)", t.n);
	{
		uint32_t e[5 * 8];
		size_t count;

		check(pc_callout_enumerate(h, e, 8, &count) == 0 && count == 3 && e[0] == 255 && e[3] == 0 && e[5 + 3] == 1,
		      "callouts: enumerate the automatic ones (%zu)", count);
	}
	pc_free(h);
	h = calloutCode("a(?C7)b(?C\"s\")", 0, 0);
	{
		uint32_t e[5 * 8];
		size_t count;

		check(pc_callout_enumerate(h, e, 8, &count) == 0 && count == 2 && e[0] == 7 && e[1] == PC_UNSET32
		      && e[5] == 0 && e[5 + 2] == 1 && e[5 + 1] != PC_UNSET32, "callouts: enumerate 7 and \"s\" (%zu)", count);
		check(pc_callout_enumerate(h, e, 1, &count) == 0 && count == 2, "callouts: enumerate counts past cap");
	}
	pc_free(h);
	check(pc_callout_enumerate(INT64_C(1) << 56, w, 1, &i) == PC_E_NOTFOUND, "callouts: enumerate a stale handle");
	/* a scan of the engine inside a callout: both answer as alone */
	h = calloutCode("\\w+(?C1)", 0, 0);
	inner = calloutCode("\\d", 0, 0);
	memset(&t, 0, sizeof t);
	t.nested = inner;
	memset(&m, 0, sizeof m);
	status = calloutScan(h, &(pc_text){ "ab cd", 5, 0, 0, 0 }, 0, 16, &t, &m);
	check(status == PC_END && m.n == 4 && t.n == 2 && t.nestedStatus == PC_END && t.nestedCount == 2,
	      "callouts: a nested scan inside the callout (%d, %zu, %d, %u)", status, m.n, t.nestedStatus, t.nestedCount);
	mfree(&m);
	pc_free(inner);
	pc_free(h);
	check(pc_scan_callouts(INT64_C(1) << 56, &(pc_text){ "a", 1, 0, 0, 0 }, 0, 0, limitsDefault, 1, (uint32_t[12]){ 0 },
	                       w, 64, traceCallout, &t) == PC_E_NOTFOUND, "callouts: a stale handle");
	check(pc_scan_callouts(INT64_C(1) << 56, &(pc_text){ "a", 1, 0, 0, 0 }, 0, 0, limitsDefault, 1, (uint32_t[12]){ 0 },
	                       w, 64, NULL, &t) == PC_E_OPTION, "callouts: no function");
	printf("-- callouts: numbered, string, automatic, enumerate, nested, JIT = interpreter\n");
}

/* What a callout does to the codes while its scan is suspended (agy's
   review of workflow 5, cbkit A1), and the answers that would pass for
   something else (A5) */
typedef struct {
	int what;                    /* 1 compile 200 codes, 2 free the scan's code, 3 free every code, 4 answer `answer` */
	int calls, answer;
	int64_t self;
	int64_t made[200];
	int nMade;
} Lifetime;

static int
lifetimeCallout(void *ctx, const pc_callout *c)
{
	Lifetime *l = ctx;
	uint32_t info[16];
	int k;

	(void)c;
	l->calls++;
	if (l->calls != 1) {
		return 0;
	}
	switch (l->what) {
	case 1:
		for (k = 0; k < 200; k++) {
			char pattern[16];
			pc_text p;

			snprintf(pattern, sizeof pattern, "x%dy", k);
			p = bytes(pattern);
			l->made[l->nMade++] = comp(&p, 0, 0, 1, info);
		}
		return 0;
	case 2:
		pc_free(l->self);
		for (k = 0; k < 20; k++) {
			pc_text p = bytes("zzzz(z)");

			l->made[l->nMade++] = comp(&p, 0, 0, 1, info);
		}
		return 0;
	case 3:
		pc_free_all();
		for (k = 0; k < 20; k++) {
			pc_text p = bytes("yyyy(y)");

			l->made[l->nMade++] = comp(&p, 0, 0, 1, info);
		}
		return 0;
	default:
		return l->answer;
	}
}

static int
lifetimeScan(int64_t h, uint32_t noJit, Lifetime *l, uint32_t *buf, size_t units)
{
	uint32_t limits[8] = { 0, 0, 0, 0, 0, 0, 0, 0 }, headerIn[12] = { 0 };

	limits[5] = noJit ? PC_L_NOJIT : 0;
	return pc_scan_callouts(h, &(pc_text){ "one two three four", 18, 0, 0, 0 }, 0, 0, limits, 16, headerIn, buf, units,
	                        lifetimeCallout, l);
}

static void
testCalloutLifetimes(void)
{
	static const int answers[] = { -1, -2, -1001, -1003, -1006 };
	uint32_t buf[12 + 16 * 2 * 3];
	Lifetime l;
	int64_t h;
	int status, k, width, mode;
	uint32_t noJit, pairs;
	size_t live;

	/* a fresh table of 64 slots, so that the compiles in the callout grow it */
	pc_shutdown();
	pc_init(UINT64_C(0xC0FFEE) + 1);
	for (noJit = 0; noJit < 2; noJit++) {
		/* the table grows from 64 slots while the scan is suspended (its
		   array moves) */
		{
			uint64_t st[PC_STAT_SLOTS];

			pc_stats(st);
			check(st[0] == 0, "callouts: no live code before (%llu)", (unsigned long long)st[0]);
		}
		h = calloutCode("(\\w+)(?C1)\\s+(\\w+)", 0, 0);
		memset(&l, 0, sizeof l);
		l.what = 1;
		status = lifetimeScan(h, noJit, &l, buf, sizeof buf / sizeof buf[0]);
		check(status == PC_END && buf[0] == 2 && buf[3] == 3 && buf[12] == 0 && buf[13] == 7 && buf[18] == 8
		      && buf[19] == 18 && l.nMade == 200 && isHandle(l.made[199]),
		      "callouts (jit %d): 200 codes compiled in a callout, the scan goes on (%d, %u)", !noJit, status, buf[0]);
		for (k = 0; k < l.nMade; k++) {
			pc_free(l.made[k]);
		}
		pc_free(h);
		/* the scan's own code freed in its callout: freed when the scan ends */
		live = pc_test_tracker_live();
		h = calloutCode("(\\w+)(?C1)\\s+(\\w+)", 0, 0);
		memset(&l, 0, sizeof l);
		l.what = 2;
		l.self = h;
		status = lifetimeScan(h, noJit, &l, buf, sizeof buf / sizeof buf[0]);
		check(status == PC_END && buf[0] == 2 && buf[3] == 3 && buf[13] == 7 && buf[19] == 18,
		      "callouts (jit %d): the scan's code freed in its callout, the scan goes on (%d, %u)", !noJit, status,
		      buf[0]);
		check(pc_handle_info(h, &width, &mode, &pairs) == PC_E_NOTFOUND, "callouts: the freed code's handle is stale");
		for (k = 0; k < l.nMade; k++) {
			pc_free(l.made[k]);
		}
		check(pc_test_tracker_live() == live, "callouts (jit %d): the freed code is freed at the end (%zu, was %zu)",
		      !noJit, pc_test_tracker_live(), live);
		/* every code freed in a callout */
		h = calloutCode("(\\w+)(?C1)\\s+(\\w+)", 0, 0);
		memset(&l, 0, sizeof l);
		l.what = 3;
		status = lifetimeScan(h, noJit, &l, buf, sizeof buf / sizeof buf[0]);
		check(status == PC_END && buf[0] == 2 && buf[13] == 7 && buf[19] == 18,
		      "callouts (jit %d): every code freed in a callout, the scan goes on (%d, %u)", !noJit, status, buf[0]);
		check(pc_handle_info(h, &width, &mode, &pairs) == PC_E_NOTFOUND, "callouts: free-all: the handle is stale");
		for (k = 0; k < l.nMade; k++) {
			pc_free(l.made[k]);
		}
		check(pc_test_tracker_live() == live, "callouts (jit %d): free-all: freed at the end (%zu, was %zu)", !noJit,
		      pc_test_tracker_live(), live);
		/* answers that pcre2_match and the engine answer for something else end the scan as -37 */
		h = calloutCode("(\\w+)(?C1)\\s+(\\w+)", 0, 0);
		for (k = 0; k < (int)(sizeof answers / sizeof answers[0]); k++) {
			memset(&l, 0, sizeof l);
			l.what = 4;
			l.answer = answers[k];
			status = lifetimeScan(h, noJit, &l, buf, sizeof buf / sizeof buf[0]);
			check(status == PC_ERROR_CALLOUT && l.calls == 1, "callouts (jit %d): the answer %d ends the scan as -37 (%d)",
			      !noJit, answers[k], status);
		}
		memset(&l, 0, sizeof l);
		l.what = 4;
		l.answer = -1000;
		status = lifetimeScan(h, noJit, &l, buf, sizeof buf / sizeof buf[0]);
		check(status == -1000, "callouts (jit %d): the answer -1000 ends the scan with it (%d)", !noJit, status);
		pc_free(h);
	}
	printf("-- callouts: codes compiled and freed inside a callout; answers -1, -2, -1001..-1006 as -37\n");
}

int
main(int argc, char **argv)
{
	Digest compile = { "compile", 0, 0 }, again = { "compile", 0, 0 };
	Digest scan = { "scan", 0, 0 }, scanAgain = { "scan", 0, 0 };
	int i, measure = 0, state;
	size_t live0;

	setvbuf(stdout, NULL, _IOLBF, 0);
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--expect-jit") == 0 && i + 1 < argc) {
			expectJit = atoi(argv[++i]);
		} else if (strcmp(argv[i], "--measure-stack") == 0) {
			measure = 1;
		} else {
			printf("usage: enginetest --expect-jit N [--measure-stack]\n");
			return 2;
		}
	}
	pc_init(UINT64_C(0xC0FFEE));
	live0 = pc_test_tracker_live();
	testInfo();
	/* the compile tests run with the probed JIT state, then (when the JIT
	   works) with the JIT disabled: the answers (the digest) must not change */
	for (state = 0; state < 2; state++) {
		Digest *d = state == 0 ? &compile : &again;
		int saved = expectJit;

		if (state == 1) {
			if (expectJit != 0) {
				break;
			}
			pc_test_force_jit_state(PC_JIT_DISABLED);
			expectJit = 3;
		}
		testOptions(d);
		testCompileErrors(d);
		testNames(d);
		testWindowable(d);
		testCorpus(d);
		testLimits(d);
		testScan(state == 0 ? &scan : &scanAgain);
		testWindows(state == 0 ? &scan : &scanAgain);
		testSubstitute(state == 0 ? &scan : &scanAgain);
		expectJit = saved;
		if (state == 1) {
			pc_test_force_jit_state(-1);
			check(again.h == compile.h && again.n == compile.n, "compile: the answers without the JIT differ");
			check(scanAgain.h == scan.h && scanAgain.n == scan.n, "scan: the answers without the JIT differ");
		}
		printf("-- compile pass %d: %llu answers\n", state, (unsigned long long)d->n);
	}
	pc_test_release_caches();
	check(pc_test_tracker_live() == live0, "compile and scan: tracker live %zu, was %zu", pc_test_tracker_live(),
	      live0);
	testHandles();
	testBudgets();
	testMessages();
	testUtf8();
	testCallouts();
	testCalloutLifetimes();
	testStack(measure);
	{
		uint64_t s[PC_STAT_SLOTS];

		pc_stats(s);
		check(s[PC_STAT_SLOTS - 1] == 0, "stats: %llu plugin bugs", (unsigned long long)s[PC_STAT_SLOTS - 1]);
		check(s[0] == 0, "stats: %llu live handles at the end", (unsigned long long)s[0]);
		printf("-- stats: compiles %llu, errors %llu, JIT codes %llu, freed %llu, stale %llu, refusals %llu\n",
		       (unsigned long long)s[5], (unsigned long long)s[6], (unsigned long long)s[7],
		       (unsigned long long)s[16], (unsigned long long)s[17], (unsigned long long)s[15]);
	}
	check(pc_test_reentrancy_check() == 0, "reentrancy: %u nested engine calls", pc_test_reentrancy_check());
	pc_shutdown();
	check(pc_test_tracker_live() == 0, "shutdown: tracker live %zu", pc_test_tracker_live());
	printf("answers %s %016llx %llu\n", compile.name, (unsigned long long)compile.h, (unsigned long long)compile.n);
	printf("answers %s %016llx %llu\n", scan.name, (unsigned long long)scan.h, (unsigned long long)scan.n);
	printf("%d checks, %d failures\n", checks, failures);
	return failures != 0;
}
