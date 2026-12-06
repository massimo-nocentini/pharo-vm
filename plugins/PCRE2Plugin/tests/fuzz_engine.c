/* fuzz_engine.c -- a libFuzzer target over the PCRE2Plugin's engine
 * (pc_compile, pc_scan, pc_substitute and their checks), built by
 * run-c-tests.sh (lane fuzz) with clang -fsanitize=fuzzer,address,undefined
 * once per code unit width: -DFUZZ_WIDTH=8 (modes 0 latin1 and 1 utf8) and
 * -DFUZZ_WIDTH=32 (modes 2 wide and 3 utf32).
 *
 * The input is a header of 24 bytes, then the pattern, the subject and the
 * replacement.  The header chooses the mode, the compile options (sometimes
 * with a refused bit), the context words, the limits words (finite and
 * small, so that a catastrophic pattern costs milliseconds), the match and
 * substitution options, the start, the maximum of records, the window size
 * passed in (header [6], state [7]), a forced window (pc_test_force_window),
 * a disabled JIT (pc_test_force_jit_state), the destination size, and the
 * kinds of the texts (bytes or words, ByteArray, read-only).  In the 32-bit
 * target the bytes F0..FF of a text stand for code points beyond Latin-1
 * (U+0100, U+03BB, a surrogate, U+10FFFF, 0x110000, 0x3FFFFF, 0xFFFFFFFF,
 * ...).
 *
 * The validated flag (limits [5] bit2) is passed as the image passes it:
 * only after a call on the same subject answered without an error (PCRE2
 * then checked the subject), never on the first call; PCRE2 reads past an
 * invalid UTF subject that it is told not to check (SPEC 3.9.4, the trust
 * note of S-M8).
 *
 * Every compile is checked against pc_compile_check; scans and
 * substitutions are resumed (FULL, INCOMPLETE, OVERFLOW with a larger
 * destination) for at most 64 calls, and every answer must keep its
 * invariants: records inside the subject (or unset), group 0 never
 * reversed, the header's next start inside the subject and moving on, the
 * written units inside the destination, the state accepted by the next
 * call, no nested engine call.  Any crash, sanitizer report, leak or
 * broken invariant (abort) fails the lane.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "pcEngine.h"

#ifndef FUZZ_WIDTH
# define FUZZ_WIDTH 8
#endif

#define REQUIRE(cond) do { if (!(cond)) abort(); } while (0)

/* -DFUZZ_TRACE: the calls on stderr, to turn a crash into a reproducer */
#ifdef FUZZ_TRACE
# include <stdio.h>
# define TRACE(...) fprintf(stderr, __VA_ARGS__)
#else
# define TRACE(...) ((void)0)
#endif

/* The compile options the plugin allows (SPEC 3.9.3) */
static const uint32_t compileBits[] = {
	0x1, 0x2, 0x4, 0x8, 0x10, 0x20, 0x40, 0x80, 0x100, 0x200, 0x400, 0x800, 0x2000, 0x4000, 0x8000, 0x10000,
	0x20000, 0x40000, 0x200000, 0x400000, 0x1000000, 0x2000000, 0x4000000, 0x8000000, 0x20000000, 0x80000000u
};
/* refused: UTF, NEVER_UTF, NO_UTF_CHECK, NEVER_BACKSLASH_C, USE_OFFSET_LIMIT (AUTO_CALLOUT, 0x4, is
   allowed since the callouts of Phase 2, above) */
static const uint32_t refusedBits[] = { 0x80000, 0x10000, 0x40000000, 0x100000, 0x800000, 0x80000 };

/* the extra options (context [4]) */
static const uint32_t extraBits[] = {
	0x1, 0x2, 0x4, 0x8, 0x10, 0x20, 0x80, 0x100, 0x200, 0x400, 0x800, 0x1000, 0x2000, 0x4000, 0x8000, 0x10000
};
/* match options: NOTBOL NOTEOL NOTEMPTY NOTEMPTY_ATSTART NO_JIT ANCHORED ENDANCHORED */
static const uint32_t matchBits[] = { 0x1, 0x2, 0x4, 0x8, 0x2000, 0x80000000u, 0x20000000 };
/* substitution: GLOBAL EXTENDED UNSET_EMPTY UNKNOWN_UNSET LITERAL */
static const uint32_t substBits[] = { 0x100, 0x200, 0x400, 0x800, 0x8000 };
/* the code points of the bytes F0..FF in the 32-bit target */
static const uint32_t wideValues[16] = {
	0x100, 0x3BB, 0xD800, 0xDFFF, 0x10FFFF, 0x110000, 0x3FFFFF, 0xFFFFFFFFu, 0x2028, 0x85, 0x301, 0x1F600,
	0xFFFE, 0x130, 0x3A3, 0x7FFFFFFF
};

static uint32_t
pick(const uint32_t *bits, size_t n, uint32_t mask)
{
	uint32_t r = 0;
	size_t i;

	for (i = 0; i < n && i < 32; i++) {
		if (mask & ((uint32_t)1 << i)) {
			r |= bits[i];
		}
	}
	return r;
}

static uint32_t
le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* A text of the bytes p[0, n): bytes, or words (wide = 1) with the bytes
   F0..FF mapped to wideValues */
typedef struct {
	pc_text t;
	void *mem;
} Text;

static void
makeText(Text *x, const uint8_t *p, size_t n, int wide, int isByteArray, int readOnly)
{
	size_t i;

	memset(x, 0, sizeof *x);
	if (wide) {
		uint32_t *w = malloc((n ? n : 1) * 4);

		REQUIRE(w != NULL);
		for (i = 0; i < n; i++) {
			w[i] = p[i] >= 0xF0 ? wideValues[p[i] - 0xF0] : p[i];
		}
		x->mem = w;
	} else {
		uint8_t *b = malloc(n ? n : 1);

		REQUIRE(b != NULL);
		if (n) {
			memcpy(b, p, n);
		}
		x->mem = b;
	}
	x->t.units = x->mem;
	x->t.length = n;
	x->t.wide = wide;
	x->t.isByteArray = isByteArray && !wide;
	x->t.readOnly = readOnly;
}

/* Scans with callouts (hd[18] & 0x80): every callout answers from the
   input (0 go on, a positive fail, a negative end), checks what PCRE2 gives
   it, and now and then runs a scan of its own (the engine's state saved
   around the callout) */
typedef struct {
	const uint8_t *hd;
	size_t length;
	unsigned calls;
	int64_t nested;
	const Text *subject;
} CalloutFuzz;

static int
fuzzCallout(void *ctx, const pc_callout *c)
{
	CalloutFuzz *f = ctx;
	uint8_t b = f->hd[(13 + f->calls++) % 24];
	uint32_t i;

	REQUIRE(c->position <= f->length && c->startMatch <= f->length && c->captureTop >= 1);
	for (i = 0; i < 2 * c->captureTop; i++) {
		REQUIRE(c->ovector[i] == SIZE_MAX || c->ovector[i] <= f->length);
	}
	REQUIRE(c->string != NULL || c->stringLength == 0);
	if (f->calls > 2000) {
		return -37;	/* (bounded) */
	}
	if ((b & 0x30) == 0x30 && f->nested != 0 && f->calls < 4) {
		uint32_t header[12] = { 0 }, buf[12 + 8], limits[8] = { 0 };

		(void)pc_scan(f->nested, &f->subject->t, 0, 0, limits, 1, header, buf, sizeof buf / 4);
	}
	return (b & 7) == 7 ? -37 - (int)(b >> 6) : (b & 7) >= 5 ? 1 + (b >> 5) : 0;
}
static void
checkScan(int64_t h, const Text *subject, const uint8_t *hd)
{
	uint32_t limits[8], header[12], *buf, pairs, options, max;
	int width, mode, calls, rc, check;
	size_t start, need, units, k;

	REQUIRE(pc_handle_info(h, &width, &mode, &pairs) == 0);
	memset(limits, 0, sizeof limits);
	limits[0] = 1 + le32(hd + 12) % 5000;
	limits[1] = 1 + (le32(hd + 12) >> 13) % 5000;
	limits[2] = 1 + hd[16] * 4;
	limits[3] = hd[17] % 4 == 0 ? 0 : hd[17] % 4 == 1 ? 1 : hd[17] % 4 == 2 ? 2 : 0xFFFFFFFFu;
	limits[4] = hd[17] >> 4;
	limits[5] = hd[18] & 3;	/* the validated flag after a call without error */
	options = pick(matchBits, 7, hd[19]) & (hd[19] & 0x80 ? ~(uint32_t)0 : ~(uint32_t)0xA0000000u);
	max = 1 + hd[20] % 5;
	start = subject->t.length ? hd[21] % (subject->t.length + 1) : 0;
	memset(header, 0, sizeof header);
	header[6] = hd[22] & 0x80 ? le32(hd + 12) : hd[22];
	if ((check = pc_scan_check(h, &subject->t, start, options, limits, max, header, &need)) != 0) {
		REQUIRE(pc_scan(h, &subject->t, start, options, limits, max, header, NULL, 0) == check);
		return;
	}
	units = need + (hd[23] & 3);
	buf = malloc(units * 4);
	REQUIRE(buf != NULL);
	for (calls = 0; calls < 64; calls++) {
		TRACE("scan start %zu options %#x limits %u %u %u %u %u %#x max %u W %u forced window %u\n", start, options,
		      limits[0], limits[1], limits[2], limits[3], limits[4], limits[5], max, header[6], (hd[7] >> 1) % 8);
		if (hd[18] & 0x80) {
			CalloutFuzz f;

			f.hd = hd;
			f.length = subject->t.length;
			f.calls = 0;
			f.nested = hd[18] & 0x40 ? h : 0;
			f.subject = subject;
			rc = pc_scan_callouts(h, &subject->t, start, options, limits, max, header, buf, units, fuzzCallout, &f);
			REQUIRE(!(buf[4] & 16));	/* never windowed */
		} else {
			rc = pc_scan(h, &subject->t, start, options, limits, max, header, buf, units);
		}
		TRACE("  -> %d k %u next %u\n", rc, buf[0], buf[1]);
		REQUIRE(rc > PC_E_NOTFOUND || rc < PC_E_ALIAS);
		REQUIRE(buf[0] <= max && buf[3] == pairs && buf[8] == 0 && buf[6] >= 1 && buf[6] <= 65536);
		for (k = 0; k < (size_t)buf[0] * pairs; k++) {
			uint32_t s = buf[12 + 2 * k], e = buf[13 + 2 * k];

			REQUIRE((s == PC_UNSET32 && e == PC_UNSET32) || (s <= subject->t.length && e <= subject->t.length));
			if (k % pairs == 0) {
				REQUIRE(s != PC_UNSET32 && s <= e);
			}
		}
		if (rc != PC_FULL && rc != PC_INCOMPLETE) {
			break;
		}
		limits[5] |= hd[18] & 4;
		REQUIRE(buf[1] <= subject->t.length && (buf[2] == 0 || buf[2] == 0x8));
		start = buf[1];
		options = (options & ~(uint32_t)0x8) | buf[2];
		header[6] = buf[6];
		header[8] = buf[8];
	}
	free(buf);
}

static void
checkSubstitute(int64_t h, const Text *subject, const Text *repl, const uint8_t *hd)
{
	uint32_t limits[8], in[12], out[12], options, pairs;
	int width, mode, calls, rc;
	size_t units, unit;
	void *dest;

	REQUIRE(pc_handle_info(h, &width, &mode, &pairs) == 0);
	memset(limits, 0, sizeof limits);
	limits[0] = 1 + le32(hd + 12) % 5000;
	limits[2] = 1 + hd[16] * 4;
	limits[3] = hd[17] % 3 == 0 ? 0 : hd[17] % 3 == 1 ? 1 : 0xFFFFFFFFu;
	limits[5] = hd[18] & 3;	/* the validated flag after a call without error */
	options = (pick(matchBits, 7, hd[19]) & ~(uint32_t)0xA0000000u) | pick(substBits, 5, hd[20]);
	memset(in, 0, sizeof in);
	in[0] = in[2] = subject->t.length ? (uint32_t)(hd[21] % (subject->t.length + 1)) : 0;
	if (hd[23] & 0x40) {
		in[2] = 0;	/* keep the prefix */
	}
	in[7] = hd[22];
	unit = width == 8 ? 1 : 4;
	units = hd[23] & 0x3F;
	if (pc_substitute_check(h, &subject->t, &repl->t, options, limits, units, in) != 0) {
		return;
	}
	dest = malloc(units ? units * unit : 1);
	REQUIRE(dest != NULL);
	for (calls = 0; calls < 64; calls++) {
		rc = pc_substitute(h, &subject->t, &repl->t, options, limits, dest, units, in, out);
		REQUIRE(rc > PC_E_NOTFOUND || rc < PC_E_ALIAS);
		REQUIRE(out[3] <= units && out[2] <= out[0] && out[0] <= subject->t.length && out[9] <= 1 && out[10] == 0);
		REQUIRE(out[1] == 0 || out[1] == 0x8);
		if (rc != PC_FULL && rc != PC_INCOMPLETE) {
			break;
		}
		limits[5] |= hd[18] & 4;
		memcpy(in, out, sizeof in);
		in[4] = 0;	/* a fresh count keeps [4] <= length + 1 for the check */
		if (rc == PC_FULL) {
			size_t bigger = (size_t)out[3] + out[5];
			void *d;

			REQUIRE(out[5] > 0 && bigger <= ((size_t)1 << 24));
			d = malloc(bigger * unit);
			REQUIRE(d != NULL);
			memcpy(d, dest, (size_t)out[3] * unit);
			free(dest);
			dest = d;
			units = bigger;
		}
		REQUIRE(pc_substitute_check(h, &subject->t, &repl->t, options, limits, units, in) == 0);
	}
	free(dest);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	const uint8_t *hd = data, *rest;
	uint32_t ctx[8], info[16], options;
	size_t n, plen, slen, rlen;
	Text pattern, subject, repl;
	int mode, check, wideSubject, widePattern;
	int64_t h;

	if (size < 24) {
		return 0;
	}
	rest = data + 24;
	n = size - 24;
	plen = n ? hd[1] % (n + 1) : 0;
	if (plen > 128) {
		plen = 128;
	}
	/* the replacement: at most 32 bytes at the end; the subject between */
	rlen = hd[2] % ((n - plen < 32 ? n - plen : 32) + 1);
	slen = n - plen - rlen;
	mode = (FUZZ_WIDTH == 8 ? 0 : 2) + (hd[0] & 1);
	widePattern = FUZZ_WIDTH == 32 ? (hd[0] & 2) == 0 : (hd[0] & 0x80) != 0;
	wideSubject = FUZZ_WIDTH == 32 ? (hd[0] & 4) == 0 : 0;
	makeText(&pattern, rest, plen, widePattern, hd[0] & 8, hd[0] & 16);
	makeText(&subject, rest + plen, slen, wideSubject, hd[0] & 8, hd[0] & 32);
	makeText(&repl, rest + plen + slen, rlen, FUZZ_WIDTH == 32 && (hd[0] & 64), 0, 0);

	options = pick(compileBits, sizeof compileBits / sizeof compileBits[0], le32(hd + 3) & 0x1FFFFFF);
	if ((hd[7] & 0xF0) == 0xF0) {
		options |= refusedBits[hd[7] % 6];
	}
	memset(ctx, 0, sizeof ctx);
	ctx[0] = hd[8] % 7;
	ctx[1] = (hd[8] >> 3) % 3;
	ctx[2] = hd[8] & 0x40 ? 64 : 0;
	ctx[3] = hd[9] % 40;
	ctx[4] = pick(extraBits, 16, (uint32_t)hd[10] | (uint32_t)(hd[11] & 0x7F) << 8);
	ctx[5] = hd[7] & 1;
	if ((hd[7] & 0x0E) == 0x0E) {
		ctx[6] = 1;	/* refused */
	}
	pc_test_force_jit_state(hd[11] & 0x80 ? PC_JIT_DISABLED : -1);
	pc_test_force_window((hd[7] >> 1) % 8 < 5 ? 0 : (hd[7] >> 1) % 8 - 3);

	TRACE("compile mode %d options %#x ctx %u %u %u %u %#x %u %u wide pattern %d length %zu jit %s\n", mode, options,
	      ctx[0], ctx[1], ctx[2], ctx[3], ctx[4], ctx[5], ctx[6], pattern.t.wide, pattern.t.length,
	      hd[11] & 0x80 ? "disabled" : "probed");
	check = pc_compile_check(&pattern.t, mode, options, ctx);
	h = pc_compile(&pattern.t, mode, options, ctx, info);
	REQUIRE(check == 0 ? !(h <= PC_E_NOTFOUND && h >= PC_E_ALIAS) : h == check);
	if (h >= ((int64_t)1 << 56)) {
		REQUIRE(info[1] + 1 <= 65536);
		if (hd[22] & 0x40) {
			checkSubstitute(h, &subject, &repl, hd);
		} else {
			checkScan(h, &subject, hd);
		}
		REQUIRE(pc_free(h) == 1);
		REQUIRE(pc_free(h) == 0);
	} else if (check == 0) {
		REQUIRE((h >= 1 && h <= 3) || (h >= 101 && h <= 220) || (h <= -3 && h >= -28) || h == PC_E_INTERNAL);
	}
	if ((hd[23] & 0x80) && (hd[22] & 0x20)) {
		pc_free_all();
	}
	pc_test_force_window(0);
	pc_test_force_jit_state(-1);
	REQUIRE(pc_test_reentrancy_check() == 0);
	free(pattern.mem);
	free(subject.mem);
	free(repl.mem);
	return 0;
}
