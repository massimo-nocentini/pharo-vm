/* enginetest.c -- tests of the PCRE2Plugin's engine (src/engine) through
 * pcEngine.h, as tests/run-c-tests.sh builds them (lanes engine, engine-gcc,
 * engine-uchar, engine-asan, engine-nojit, engine-jitrefused, engine-wasm),
 * with -DPC_TESTING.  PCRE2's own pcre2.h (width 0) is included for the
 * option constants and the reference loops only.
 *
 *   enginetest --expect-jit N [--measure-stack]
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
	check(info.stackGuardKiB == (WASM ? 256u : 512u), "info: stack guard");
	printf("-- info: JIT state %u, target '%s'\n", info.jitState, info.jitTarget);
}


/*** Compile ***/

static const uint32_t compileAllowed[] = {
	PCRE2_ALLOW_EMPTY_CLASS, PCRE2_ALT_BSUX, PCRE2_CASELESS, PCRE2_DOLLAR_ENDONLY, PCRE2_DOTALL,
	PCRE2_DUPNAMES, PCRE2_EXTENDED, PCRE2_FIRSTLINE, PCRE2_MATCH_UNSET_BACKREF, PCRE2_MULTILINE,
	PCRE2_NEVER_UCP, PCRE2_NO_AUTO_CAPTURE, PCRE2_NO_AUTO_POSSESS, PCRE2_NO_DOTSTAR_ANCHOR,
	PCRE2_NO_START_OPTIMIZE, PCRE2_UCP, PCRE2_UNGREEDY, PCRE2_ALT_CIRCUMFLEX, PCRE2_ALT_VERBNAMES,
	PCRE2_EXTENDED_MORE, PCRE2_LITERAL, PCRE2_ALT_EXTENDED_CLASS, PCRE2_ENDANCHORED, PCRE2_ANCHORED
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
	/* 100,000 nested groups (atomic: capturing groups stop at 65535, error
	   197) with the limit at 2^31 - 1: clamped (119); with the cap lifted,
	   60,000 of them (PCRE2 counts the nesting in 16 bits: 100,000 gives
	   error 122) stop at the compile stack guard (133); never a crash */
	s = nested("(?>", 100000);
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
		ref = 0;
		for (i = a; i < b; i++) {
			ref += (data[i] & 0xC0) != 0x80;
		}
		check(pc_utf8_count(data + a, b - a) == ref, "utf8: count [%zu, %zu)", a, b);
		from = a;
		count = (seed >> 7) % 300;
		want = from;
		for (i = 0; i < count && want < n; i++) {
			want++;
			while (want < n && (data[want] & 0xC0) == 0x80) {
				want++;
			}
		}
		check(pc_utf8_skip(data, n, from, count) == want, "utf8: skip %zu from %zu", count, from);
	}
	check(pc_utf8_skip(data, 10, 11, 1) == 10, "utf8: skip from beyond the end");
	check(pc_utf8_skip(data, 10, 10, 5) == 10, "utf8: skip from the end");
	check(pc_utf8_skip((const uint8_t *)"\xCE\xBB\xCE\xBB" "a", 5, 0, 2) == 4, "utf8: skip two lambdas");
	check(pc_utf8_count((const uint8_t *)"\xCE\xBB\xCE\xBB" "a", 5) == 3, "utf8: count");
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


int
main(int argc, char **argv)
{
	Digest compile = { "compile", 0, 0 }, again = { "compile", 0, 0 };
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
		expectJit = saved;
		if (state == 1) {
			pc_test_force_jit_state(-1);
			check(again.h == compile.h && again.n == compile.n, "compile: the answers without the JIT differ");
		}
		printf("-- compile pass %d: %llu answers\n", state, (unsigned long long)d->n);
	}
	check(pc_test_tracker_live() == live0, "compile: tracker live %zu, was %zu", pc_test_tracker_live(), live0);
	testHandles();
	testBudgets();
	testMessages();
	testUtf8();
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
	printf("%d checks, %d failures\n", checks, failures);
	return failures != 0;
}
