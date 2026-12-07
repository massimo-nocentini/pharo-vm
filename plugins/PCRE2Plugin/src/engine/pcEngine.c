/* pcEngine.c -- the width-independent part of the PCRE2Plugin's engine: the
 * module's life cycle (pc_init, pc_shutdown), what primitiveInfo and
 * primitiveStatistics answer, the budgets, the checks of the compile
 * arguments, the conversion of patterns to the width of their mode, the
 * handle table's codes (compile, free, free-all, name table), the checks,
 * limits and words of scanning and substitution (the loop itself is in
 * the width files), PCRE2's error messages and the UTF-8 helpers.  It dispatches to the width files
 * (pcWidth8.c, pcWidth32.c).  It includes pcre2.h with
 * PCRE2_CODE_UNIT_WIDTH 0, so it names every PCRE2 function with its width
 * suffix (_8 or _32).
 *
 * The JIT state is decided once per load, in pc_init:
 *   - PC_JIT_NOT_BUILT when the libraries have no JIT (PCRE2_CONFIG_JIT
 *     answers 0: Emscripten, or PCRE2_PLUGIN_JIT OFF); the probe below is
 *     then never called (it would answer PCRE2_ERROR_JIT_UNSUPPORTED);
 *   - PC_JIT_DISABLED when the environment variable PHARO_PCRE2_NO_JIT is
 *     set to anything but "" or "0": no executable memory is touched;
 *   - else the probe pcre2_jit_compile_8(NULL, PCRE2_JIT_TEST_ALLOC), which
 *     maps and unmaps 32 bytes of executable memory once per process:
 *     0 gives PC_JIT_WORKS, any error PC_JIT_NO_MEMORY.  The unused
 *     executable memory is released at once, then (macOS arm64) the thread
 *     is put back in executable mode for the Cogit.
 *
 * Budgets (SPEC 3.7): the compiled budget bounds the C bytes of the live
 * codes plus their JIT code; the transient budget bounds what one call
 * allocates besides (compile workspace, converted patterns, match data,
 * heap frames).  A compile may use cap = live + remaining compiled budget +
 * transient budget; the new code is then charged (C bytes it kept +
 * PCRE2_INFO_JITSIZE) and refused with PC_OVER_BUDGET when that exceeds the
 * remaining compiled budget.
 */

#ifndef PCRE2_CODE_UNIT_WIDTH
# define PCRE2_CODE_UNIT_WIDTH 0
#endif
#ifndef PCRE2_STATIC
# define PCRE2_STATIC	/* never dllimport: the libraries are linked in statically */
#endif

#include <stdlib.h>
#include <string.h>

#include "pcre2.h"
#include "pcPrivate.h"

#ifndef PHARO_PCRE2_VERSION	/* cmake/plugins.cmake gives the pin */
# define PHARO_PCRE2_VERSION "10.49"
#endif

/* The compile options the image may pass (SPEC 3.9.3); MATCH_INVALID_UTF in
   the UTF modes only; AUTO_CALLOUT (a callout before every item: the image
   matches such a code with a callout block, pc_scan_callouts; without one
   PCRE2 skips its callouts).  UTF, NEVER_UTF, NO_UTF_CHECK,
   NEVER_BACKSLASH_C and USE_OFFSET_LIMIT are refused: the plugin sets the
   ones it wants itself. */
#define PC_COMPILE_ALLOWED (PCRE2_ALLOW_EMPTY_CLASS | PCRE2_ALT_BSUX | PCRE2_CASELESS | PCRE2_DOLLAR_ENDONLY \
	| PCRE2_DOTALL | PCRE2_DUPNAMES | PCRE2_EXTENDED | PCRE2_FIRSTLINE | PCRE2_MATCH_UNSET_BACKREF \
	| PCRE2_MULTILINE | PCRE2_NEVER_UCP | PCRE2_NO_AUTO_CAPTURE | PCRE2_NO_AUTO_POSSESS \
	| PCRE2_NO_DOTSTAR_ANCHOR | PCRE2_NO_START_OPTIMIZE | PCRE2_UCP | PCRE2_UNGREEDY | PCRE2_ALT_CIRCUMFLEX \
	| PCRE2_ALT_VERBNAMES | PCRE2_EXTENDED_MORE | PCRE2_LITERAL | PCRE2_ALT_EXTENDED_CLASS \
	| PCRE2_ENDANCHORED | PCRE2_ANCHORED | PCRE2_MATCH_INVALID_UTF | PCRE2_AUTO_CALLOUT)
/* The extra options (context word [4]); ALLOW_SURROGATE_ESCAPES in the UTF
   modes only; ALLOW_LOOKAROUND_BSK is refused (it lets \K make start > end) */
#define PC_EXTRA_ALLOWED (PCRE2_EXTRA_ALLOW_SURROGATE_ESCAPES | PCRE2_EXTRA_BAD_ESCAPE_IS_LITERAL \
	| PCRE2_EXTRA_MATCH_WORD | PCRE2_EXTRA_MATCH_LINE | PCRE2_EXTRA_ESCAPED_CR_IS_LF | PCRE2_EXTRA_ALT_BSUX \
	| PCRE2_EXTRA_CASELESS_RESTRICT | PCRE2_EXTRA_ASCII_BSD | PCRE2_EXTRA_ASCII_BSS | PCRE2_EXTRA_ASCII_BSW \
	| PCRE2_EXTRA_ASCII_POSIX | PCRE2_EXTRA_ASCII_DIGIT | PCRE2_EXTRA_PYTHON_OCTAL | PCRE2_EXTRA_NO_BS0 \
	| PCRE2_EXTRA_NEVER_CALLOUT | PCRE2_EXTRA_TURKISH_CASING)

static int initialised;
static uint32_t jitState;
#ifdef PC_TESTING
static uint32_t probedJitState;		/* what pc_test_force_jit_state(-1) restores */
#endif
static uint64_t compiledBudget = PC_COMPILED_BUDGET;
static uint64_t transientBudget = PC_TRANSIENT_BUDGET;
static uint64_t compiledBytes;		/* C bytes of the live codes */
static uint64_t jitBytes;		/* their JIT code */
static size_t jitFreed8, jitFreed32;	/* JIT bytes freed since the last sweep, per width */
static uint32_t parensCap = (uint32_t)PC_PARENS_CAP;
static char pcre2Version[32];
static char jitTarget[96];
static char unicodeVersion[32];
static uint32_t linkSize;
#ifdef PC_TESTING
static int depth;			/* engine calls in progress (single-threaded: 0 or 1) */
static uint32_t nested;			/* calls that found depth > 0 */
#endif
static uintptr_t stackBase;		/* the address pc_compile recorded for the guard */

PC_API uint64_t pc_stat[PC_STAT_SLOTS];

/* Test builds count the engine calls that start while another is in
   progress (the VM calls primitives from one thread: always 0) */
static void
enter(void)
{
#ifdef PC_TESTING
	if (depth != 0) {
		nested++;
	}
	depth++;
#endif
}

static void
leave(void)
{
#ifdef PC_TESTING
	depth--;
#endif
}

/* A string of PCRE2_CONFIG_* into buf, or "" */
static void
configString(uint32_t what, char *buf, size_t cap)
{
	int needed = pcre2_config_8(what, NULL);

	buf[0] = 0;
	if (needed > 0 && (size_t)needed <= cap && pcre2_config_8(what, buf) > 0) {
		buf[cap - 1] = 0;
	} else {
		buf[0] = 0;
	}
}

static int
jitDisabledByEnvironment(void)
{
	const char *value = getenv("PHARO_PCRE2_NO_JIT");

	return value != NULL && value[0] != 0 && strcmp(value, "0") != 0;
}

/* 1 when the process can map executable memory (the JIT is built) */
static int
jitProbe(void)
{
	int ok = pcre2_jit_compile_8(NULL, PCRE2_JIT_TEST_ALLOC) == 0;

	pcre2_jit_free_unused_memory_8(NULL);
	PC_JIT_EXEC_MODE();
	return ok;
}

PC_API int
pc_init(uint64_t seed)
{
	uint32_t built = 0;
	char *space;

	if (initialised) {
		return 0;
	}
	configString(PCRE2_CONFIG_VERSION, pcre2Version, sizeof pcre2Version);
	if ((space = strchr(pcre2Version, ' ')) != NULL) {
		*space = 0;	/* "10.49 2026-09-28" -> "10.49" */
	}
	configString(PCRE2_CONFIG_UNICODE_VERSION, unicodeVersion, sizeof unicodeVersion);
	if (pcre2_config_8(PCRE2_CONFIG_LINKSIZE, &linkSize) < 0) {
		linkSize = 0;
	}
	if (pcre2_config_8(PCRE2_CONFIG_JIT, &built) < 0) {
		built = 0;
	}
	jitTarget[0] = 0;
	if (!built) {
		jitState = PC_JIT_NOT_BUILT;
	} else {
		configString(PCRE2_CONFIG_JITTARGET, jitTarget, sizeof jitTarget);
		if (jitDisabledByEnvironment()) {
			jitState = PC_JIT_DISABLED;
		} else {
			jitState = jitProbe() ? PC_JIT_WORKS : PC_JIT_NO_MEMORY;
		}
	}
#ifdef PC_TESTING
	probedJitState = jitState;
#endif
	memset(pc_stat, 0, sizeof pc_stat);
	compiledBytes = jitBytes = 0;
	jitFreed8 = jitFreed32 = 0;
	pc_track_end();
	/* the contexts; a failure here shows later as PC_OVER_BUDGET */
	(void)pc_w8_init();
	(void)pc_w32_init();
	pc_table_new_nonce(seed);
	initialised = 1;
	return 0;
}

/* The codes that a scan with callouts runs (agy's review of workflow 5,
   cbkit A1).  A callout may compile (the table grows: its array moves) or
   free codes (release, primFreeAll, a finalization), the scan's own among
   them, while PCRE2 is suspended in that scan's code on the operation's
   stack.  So such a scan matches with a copy of its slot, and its code
   stays in this list, one node on the scan's own stack, until it returns:
   a free of a code in the list removes its slot (the handle is stale at
   once) but keeps the code and its JIT memory until the last scan of it
   ends.  The scans without callouts never call out, and are not listed. */
typedef struct pcBusy {
	struct pcBusy *next;
	void *code;
	int doomed;             /* freed while running: the last scan of the code frees it */
	pc_slot removed;        /* the removed slot, when doomed */
} pcBusy;

static pcBusy *busyCodes;

static void freeCodeNow(const pc_slot *slot);

/* Frees the code of a removed slot and its accounting, or leaves that to
   the end of the scans with callouts that run it */
static void
freeCode(const pc_slot *slot)
{
	pcBusy *b;

	for (b = busyCodes; b != NULL; b = b->next) {
		if (b->code == slot->code) {
			b->doomed = 1;
			b->removed = *slot;
			return;
		}
	}
	freeCodeNow(slot);
}

static void
busyBegin(pcBusy *node, void *code)
{
	node->code = code;
	node->doomed = 0;
	node->next = busyCodes;
	busyCodes = node;
}

static void
busyEnd(pcBusy *node)
{
	pcBusy **link, *b;

	for (link = &busyCodes; *link != NULL; link = &(*link)->next) {
		if (*link == node) {
			*link = node->next;
			break;
		}
	}
	if (!node->doomed) {
		return;
	}
	/* another scan of the same code still runs: the free is its own */
	for (b = busyCodes; b != NULL; b = b->next) {
		if (b->code == node->code) {
			b->doomed = 1;
			b->removed = node->removed;
			return;
		}
	}
	freeCodeNow(&node->removed);
}

static void
freeCodeNow(const pc_slot *slot)
{
	compiledBytes -= slot->chargedBytes;
	jitBytes -= slot->jitBytes;
	if (slot->width == 8) {
		pc_w8_free(slot->code);
		jitFreed8 += slot->jitBytes;
		if (jitFreed8 > PC_JIT_SWEEP_BYTES) {
			pc_w8_free_unused_jit();
			jitFreed8 = 0;
		}
	} else {
		pc_w32_free(slot->code);
		jitFreed32 += slot->jitBytes;
		if (jitFreed32 > PC_JIT_SWEEP_BYTES) {
			pc_w32_free_unused_jit();
			jitFreed32 = 0;
		}
	}
	pc_stat[PC_ST_FREED]++;
}

static int
freeEveryCode(void)
{
	uint32_t cursor = 0;
	pc_slot slot;
	int count = 0;

	while (pc_table_remove_next(&cursor, &slot)) {
		freeCode(&slot);
		count++;
	}
	return count;
}

PC_API void
pc_shutdown(void)
{
	if (!initialised) {
		return;
	}
	enter();
	(void)freeEveryCode();
	pc_table_release();
	pc_w8_shutdown();
	pc_w32_shutdown();
	if (jitState != PC_JIT_NOT_BUILT) {
		/* both widths: sljit is static inside each library, with its own
		   executable allocator */
		pc_w8_free_unused_jit();
		pc_w32_free_unused_jit();
	}
	initialised = 0;
	leave();
}

PC_API void
pc_info(pc_info_t *out)
{
	if (!initialised) {
		pc_init(0);
	}
	memset(out, 0, sizeof *out);
	out->protocol = PC_PROTOCOL;
	out->pluginVersion = PC_PLUGIN_VERSION;
	out->pcre2Version = pcre2Version[0] ? pcre2Version : PHARO_PCRE2_VERSION;
	out->platform = PC_PLATFORM;
	out->jitState = jitState;
	out->jitTarget = jitTarget;
	out->unicodeVersion = unicodeVersion;
	out->linkSize = linkSize;
	out->matchLimit = PC_MATCH_LIMIT;
	out->depthLimit = PC_DEPTH_LIMIT;
	out->heapLimitKiB = PC_HEAP_LIMIT_KIB;
	out->timeSliceMs = PC_TIME_SLICE_MS;
	out->jitStackMaxKiB = jitState == PC_JIT_NOT_BUILT ? 0 : PC_JIT_STACK_MAX_KIB;
	out->maxPatternLength = PC_MAX_PATTERN_UNITS;
	out->compiledBudget = compiledBudget;
	out->transientBudget = transientBudget;
	out->maxHandles = PC_MAX_HANDLES;
	out->parensCap = parensCap;
	out->stackGuardKiB = PC_STACK_GUARD_KIB;
}

PC_API void
pc_stats(uint64_t out[20])
{
	size_t held = (size_t)compiledBytes;

	memcpy(out, pc_stat, sizeof pc_stat);
	out[PC_ST_HANDLES] = pc_table_live();
	out[PC_ST_COMPILED_BYTES] = compiledBytes;
	out[PC_ST_JIT_BYTES] = jitBytes;
	/* what PCRE2 holds besides the codes: contexts, match data, frames */
	out[PC_ST_TRANSIENT_LIVE] = pc_tracker.live > held ? pc_tracker.live - held : 0;
}

PC_API void
pc_set_budgets(uint64_t compiled, uint64_t transient)
{
	compiledBudget = compiled == 0 ? PC_COMPILED_BUDGET : compiled > PC_COMPILED_CAP ? PC_COMPILED_CAP : compiled;
	transientBudget = transient == 0 ? PC_TRANSIENT_BUDGET : transient > PC_TRANSIENT_CAP ? PC_TRANSIENT_CAP : transient;
}

static uint64_t
remainingCompiled(void)
{
	uint64_t used = compiledBytes + jitBytes;

	return used >= compiledBudget ? 0 : compiledBudget - used;
}

/* The transient peak of a call that ends now */
static void
notePeak(size_t entryLive)
{
	uint64_t peak = pc_tracker.peak > entryLive ? pc_tracker.peak - entryLive : 0;

	if (peak > pc_stat[PC_ST_TRANSIENT_PEAK]) {
		pc_stat[PC_ST_TRANSIENT_PEAK] = peak;
	}
}

/* The address of the caller's frame on the C stack.  GCC and clang give the
   frame address itself: the address of a local can be in ASan's fake stack
   (a heap block, with detect_stack_use_after_return).  Emscripten's locals
   whose address is taken live on its shadow stack, which is what grows. */
#if (defined(__GNUC__) || defined(__clang__)) && !defined(__EMSCRIPTEN__)
# define PC_STACK_HERE(local) ((void)(local), (uintptr_t)__builtin_frame_address(0))
#else
# define PC_STACK_HERE(local) ((uintptr_t)&(local))
#endif

PC_API int
pc_stack_guard(uint32_t level, void *data)
{
	volatile char here = 0;
	uintptr_t now = PC_STACK_HERE(here);
	uintptr_t used = now < stackBase ? stackBase - now : now - stackBase;

	(void)level;
	(void)data;
	return used > (uintptr_t)(PC_STACK_GUARD_KIB << 10);
}


/*** Patterns ***/

/* The pattern in the units of its mode's width (SPEC 3.4): the pattern's
   own units when they fit, else a tracked copy (*copy, to be freed) */
typedef struct {
	const void *units;
	size_t length;
	void *copy;
	size_t bad;		/* PC_NOT_REPRESENTABLE: the index of the character */
	int converted;
	int encoded;		/* mode 1 from a ByteString or a WideString: offsets are bytes of UTF-8 */
} pc_converted;

static size_t
utf8Length(uint32_t c)
{
	return c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
}

static uint8_t *
utf8Put(uint8_t *p, uint32_t c)
{
	if (c < 0x80) {
		*p++ = (uint8_t)c;
	} else if (c < 0x800) {
		*p++ = (uint8_t)(0xC0 | (c >> 6));
		*p++ = (uint8_t)(0x80 | (c & 0x3F));
	} else if (c < 0x10000) {
		*p++ = (uint8_t)(0xE0 | (c >> 12));
		*p++ = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
		*p++ = (uint8_t)(0x80 | (c & 0x3F));
	} else {
		*p++ = (uint8_t)(0xF0 | (c >> 18));
		*p++ = (uint8_t)(0x80 | ((c >> 12) & 0x3F));
		*p++ = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
		*p++ = (uint8_t)(0x80 | (c & 0x3F));
	}
	return p;
}

/* 0, PC_NOT_REPRESENTABLE (out->bad set) or PC_OVER_BUDGET */
static int
convertPattern(const pc_text *pattern, int mode, pc_converted *out)
{
	size_t n = pattern->length, i;

	memset(out, 0, sizeof *out);
	out->units = pattern->units;
	out->length = n;
	if (mode == PC_MODE_LATIN1) {
		const uint32_t *w = pattern->units;
		uint8_t *b;

		if (!pattern->wide) {
			return 0;
		}
		for (i = 0; i < n; i++) {
			if (w[i] > 0xFF) {
				out->bad = i;
				return PC_NOT_REPRESENTABLE;
			}
		}
		if ((b = pc_track_malloc(n + 1, NULL)) == NULL) {
			return PC_OVER_BUDGET;
		}
		for (i = 0; i < n; i++) {
			b[i] = (uint8_t)w[i];
		}
		out->copy = b;
	} else if (mode == PC_MODE_UTF8) {
		size_t bytes = 0;
		uint8_t *b, *p;

		if (!pattern->wide && pattern->isByteArray) {
			return 0;	/* UTF-8 already: PCRE2 checks it */
		}
		for (i = 0; i < n; i++) {
			uint32_t c = pattern->wide ? ((const uint32_t *)pattern->units)[i] : ((const uint8_t *)pattern->units)[i];

			if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
				out->bad = i;
				return PC_NOT_REPRESENTABLE;
			}
			bytes += utf8Length(c);
		}
		if ((b = pc_track_malloc(bytes + 1, NULL)) == NULL) {
			return PC_OVER_BUDGET;
		}
		p = b;
		for (i = 0; i < n; i++) {
			p = utf8Put(p, pattern->wide ? ((const uint32_t *)pattern->units)[i]
			                             : ((const uint8_t *)pattern->units)[i]);
		}
		out->copy = b;
		out->length = bytes;
		out->encoded = 1;
	} else {
		const uint8_t *b = pattern->units;
		uint32_t *w;

		if (pattern->wide) {
			return 0;
		}
		if (n > (SIZE_MAX - 4) / 4 || (w = pc_track_malloc((n + 1) * 4, NULL)) == NULL) {
			return PC_OVER_BUDGET;
		}
		for (i = 0; i < n; i++) {
			w[i] = b[i];
		}
		out->copy = w;
	}
	out->units = out->copy;
	out->converted = 1;
	return 0;
}

/* Conservative: the pattern's units hold one of the ASCII sequences that
   change how PCRE2 moves between start positions (\G, (*COMMIT), (*SKIP),
   (*NOTEMPTY_ATSTART)), whatever their context; such codes are never
   windowed (SPEC section 10, D-WIN) */
static int
hasSequence(const pc_text *p, const char *what)
{
	size_t k = strlen(what), i, j;

	if (p->length < k) {
		return 0;
	}
	for (i = 0; i + k <= p->length; i++) {
		for (j = 0; j < k; j++) {
			uint32_t c = p->wide ? ((const uint32_t *)p->units)[i + j] : ((const uint8_t *)p->units)[i + j];

			if (c != (uint8_t)what[j]) {
				break;
			}
		}
		if (j == k) {
			return 1;
		}
	}
	return 0;
}

static int
windowable(const pc_text *pattern, uint32_t allOptions)
{
	return !(allOptions & (PCRE2_ANCHORED | PCRE2_FIRSTLINE))
	    && !hasSequence(pattern, "\\G") && !hasSequence(pattern, "COMMIT")
	    && !hasSequence(pattern, "SKIP") && !hasSequence(pattern, "NOTEMPTY_ATSTART");
}

/* Whether a code can call _pcre2_was_newline_8, whose reads the guarded
   copy of pc_scan and pc_substitute keeps inside a mode-1 subject (see
   needsGuard).  In PCRE2 10.49 only pcre2_match's interpreter calls it,
   through WAS_NEWLINE, and only for a newline that is not fixed (ANY,
   ANYCRLF: pcre2_internal.h:487): at OP_CIRCM, a multiline ^ (needs a '^'
   in the pattern, or MATCH_LINE's), and in the startline scan (STARTLINE,
   PCRE2_INFO_FIRSTCODETYPE 2: all branches start with a multiline ^ or a
   non-DOTALL .*) (pcre2_match.c:6643, 7768, 7776).  Conservative: any '^'
   unit counts, in a class or escaped too.  The JIT is guarded the same way,
   untested apart (c-engine-2: the copy was made for every mode-1 code). */
static int
needsWasNewlineGuard(const pc_text *pattern, int mode, uint32_t extra, const pc_cresult *r)
{
	return mode == PC_MODE_UTF8 && (r->newline == PCRE2_NEWLINE_ANY || r->newline == PCRE2_NEWLINE_ANYCRLF)
	    && (hasSequence(pattern, "^") || (extra & PCRE2_EXTRA_MATCH_LINE) || r->firstCodeType == 2);
}

static uint32_t
saturate32(size_t n)
{
	return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

/* Checks what the image passed; 0 or PC_E_* */
static int
checkCompileArguments(const pc_text *pattern, int mode, uint32_t options, const uint32_t ctx[8])
{
	int utf = mode == PC_MODE_UTF8 || mode == PC_MODE_UTF32;

	if (mode < PC_MODE_LATIN1 || mode > PC_MODE_UTF32) {
		return PC_E_OPTION;
	}
	if ((options & ~(uint32_t)PC_COMPILE_ALLOWED) != 0 || (!utf && (options & PCRE2_MATCH_INVALID_UTF))) {
		return PC_E_OPTION;
	}
	if (ctx[0] > PCRE2_NEWLINE_NUL || ctx[1] > PCRE2_BSR_ANYCRLF || ctx[5] > 1 || ctx[6] != 0 || ctx[7] != 0) {
		return PC_E_OPTION;
	}
	if ((ctx[4] & ~(uint32_t)PC_EXTRA_ALLOWED) != 0 || (!utf && (ctx[4] & PCRE2_EXTRA_ALLOW_SURROGATE_ESCAPES))) {
		return PC_E_OPTION;
	}
	if (pattern->length > UINT32_MAX - 1 || (pattern->units == NULL && pattern->length != 0)) {
		return PC_E_KIND;
	}
	return 0;
}

/* JIT status of compile's info[6] (SPEC 3.9.3) */
static uint32_t
jitStatus(int requested, const pc_cresult *r)
{
	if (jitState == PC_JIT_NOT_BUILT) {
		return 2;
	}
	if (!requested || jitState == PC_JIT_DISABLED) {
		return 1;
	}
	if (r->jitSize > 0) {
		return 0;
	}
	if (r->jitRc == 0) {
		return 1;		/* (*NO_JIT) */
	}
	if (r->jitRc == PCRE2_ERROR_NOMEMORY && !jitProbe()) {
		return 3;
	}
	return 4;
}

PC_API int
pc_compile_check(const pc_text *pattern, int mode, uint32_t options, const uint32_t ctx[8])
{
	return checkCompileArguments(pattern, mode, options, ctx);
}

PC_API int64_t
pc_compile(const pc_text *pattern, int mode, uint32_t options, const uint32_t ctx[8], uint32_t info[16])
{
	volatile char base = 0;
	pc_converted conv;
	pc_cargs args;
	pc_cresult r;
	pc_slot slot;
	size_t liveBefore;
	uint64_t room, charge;
	int64_t handle = 0;
	int status, wide = mode >= PC_MODE_WIDE;

	if ((status = checkCompileArguments(pattern, mode, options, ctx)) != 0) {
		return status;
	}
	if (!initialised) {
		pc_init(0);
	}
	enter();
	stackBase = PC_STACK_HERE(base);
	memset(info, 0, PC_INFO_WORDS * sizeof info[0]);
	pc_stat[PC_ST_COMPILES]++;
	liveBefore = pc_tracker.live;
	room = remainingCompiled();
	pc_track_begin(room + transientBudget);
	if ((status = convertPattern(pattern, mode, &conv)) != 0) {
		if (status == PC_NOT_REPRESENTABLE) {
			info[0] = saturate32(conv.bad);
		} else {
			pc_stat[PC_ST_BUDGET_REFUSALS]++;
		}
		pc_stat[PC_ST_COMPILE_ERRORS]++;
		goto done;
	}
	/* PCRE2_LITERAL refuses NEVER_UTF and NEVER_BACKSLASH_C (error 192), which
	   mean nothing for a literal pattern ((*UTF) and \C are not parsed in it) */
	args.options = options | PCRE2_USE_OFFSET_LIMIT
	             | (options & PCRE2_LITERAL ? 0 : PCRE2_NEVER_BACKSLASH_C)
	             | (mode == PC_MODE_UTF8 || mode == PC_MODE_UTF32 ? PCRE2_UTF
	                : options & PCRE2_LITERAL ? 0 : PCRE2_NEVER_UTF);
	args.newline = ctx[0] != 0 ? ctx[0] : PCRE2_NEWLINE_LF;
	args.bsr = ctx[1] != 0 ? ctx[1] : PCRE2_BSR_UNICODE;
	args.maxLength = ctx[2] == 0 || ctx[2] > PC_MAX_PATTERN_UNITS ? (size_t)PC_MAX_PATTERN_UNITS : ctx[2];
	args.parens = ctx[3] == 0 ? PC_PARENS_DEFAULT : ctx[3] > parensCap ? parensCap : ctx[3];
	args.extra = ctx[4];
	args.maxCompiled = room > SIZE_MAX ? SIZE_MAX : (size_t)room;
	args.jit = ctx[5] == 1 && (jitState == PC_JIT_WORKS || jitState == PC_JIT_NO_MEMORY);
	if (wide) {
		pc_w32_compile(conv.units, conv.length, &args, &r);
	} else {
		pc_w8_compile(conv.units, conv.length, &args, &r);
	}
	if (r.code == NULL) {
		pc_stat[PC_ST_COMPILE_ERRORS]++;
		if ((r.error == PCRE2_ERROR_HEAP_FAILED && pc_tracker.refused)
		    || r.error == PCRE2_ERROR_PATTERN_COMPILED_SIZE_TOO_BIG) {
			pc_stat[PC_ST_BUDGET_REFUSALS]++;
			status = PC_OVER_BUDGET;
		} else {
			/* a byte offset in a pattern the plugin encoded: back to characters */
			info[0] = saturate32(conv.encoded ? pc_utf8_count(conv.units, r.errorOffset < conv.length
			                                                              ? r.errorOffset : conv.length)
			                                  : r.errorOffset);
			status = r.error;
		}
		goto done;
	}
	pc_track_free(conv.copy, NULL);
	conv.copy = NULL;
	if (r.jitCalled && r.jitSize == 0 && r.jitRc != 0) {
		pc_stat[PC_ST_JIT_FAILURES]++;
	}
	charge = (pc_tracker.live > liveBefore ? pc_tracker.live - liveBefore : 0) + (uint64_t)r.jitSize;
	memset(&slot, 0, sizeof slot);
	slot.code = r.code;
	slot.width = wide ? 32 : 8;
	slot.mode = (uint8_t)mode;
	slot.pairs = r.captures + 1;
	slot.maxLookbehind = r.maxLookbehind;
	slot.newline = r.newline;
	slot.chargedBytes = pc_tracker.live > liveBefore ? pc_tracker.live - liveBefore : 0;
	slot.jitBytes = r.jitSize;
	slot.flags = (r.jitSize > 0 ? PC_S_JIT : 0) | (r.allOptions & PCRE2_UTF ? PC_S_UTF : 0)
	           | (needsWasNewlineGuard(pattern, mode, ctx[4], &r) ? PC_S_GUARD : 0)
	           | (windowable(pattern, r.allOptions) ? 0 : PC_S_NOWINDOW);
	if (charge > room) {
		status = PC_OVER_BUDGET;
	} else if ((status = pc_table_add(&slot, &handle)) < 0) {
		status = PC_OVER_BUDGET;
	}
	if (status != 0) {
		if (wide) {
			pc_w32_free(r.code);
		} else {
			pc_w8_free(r.code);
		}
		pc_stat[PC_ST_BUDGET_REFUSALS] += status == PC_OVER_BUDGET;
		goto done;
	}
	compiledBytes += slot.chargedBytes;
	jitBytes += slot.jitBytes;
	pc_stat[PC_ST_JIT_CODES] += r.jitSize > 0;
	info[1] = r.captures;
	info[2] = r.nameCount;
	info[3] = r.nameEntrySize;
	info[4] = r.allOptions;
	info[5] = r.extraOptions;
	info[6] = jitStatus(args.jit || ctx[5] == 1, &r);
	info[7] = (uint32_t)r.jitRc;
	info[8] = saturate32(r.jitSize);
	info[9] = saturate32(r.size);
	info[10] = r.backrefMax;
	info[11] = r.minLength;
	info[12] = r.matchEmpty;
	info[13] = r.maxLookbehind;
	info[14] = r.newline;
	info[15] = (!(slot.flags & PC_S_NOWINDOW) && r.jitSize > 0 ? PC_INFO_WINDOWABLE : 0)
	         | (r.hasCrOrLf ? PC_INFO_HASCRORLF : 0) | (conv.converted ? PC_INFO_CONVERTED : 0);
	status = 0;
done:
	pc_track_free(conv.copy, NULL);
	notePeak(liveBefore);
	pc_track_end();
	leave();
	return status != 0 ? status : handle;
}

PC_API int
pc_free(int64_t handle)
{
	pc_slot slot;
	int freed;

	if (!initialised) {
		return 0;
	}
	enter();
	if ((freed = pc_table_remove(handle, &slot)) != 0) {
		freeCode(&slot);
	} else {
		pc_stat[PC_ST_STALE]++;
	}
	leave();
	return freed;
}

PC_API int
pc_free_all(void)
{
	int count;

	if (!initialised) {
		pc_init(0);
	}
	enter();
	count = freeEveryCode();
	if (jitState != PC_JIT_NOT_BUILT) {
		pc_w8_free_unused_jit();
		pc_w32_free_unused_jit();
		jitFreed8 = jitFreed32 = 0;
	}
	pc_table_new_nonce(pc_now_us());
	leave();
	return count;
}

PC_API int
pc_handle_info(int64_t handle, int *width, int *mode, uint32_t *pairs)
{
	pc_slot *slot = initialised ? pc_table_get(handle) : NULL;

	if (slot == NULL) {
		pc_stat[PC_ST_STALE]++;
		return PC_E_NOTFOUND;
	}
	*width = slot->width;
	*mode = slot->mode;
	*pairs = slot->pairs;
	return 0;
}

PC_API int
pc_name_table(int64_t handle, uint8_t *dst, size_t cap, size_t *written)
{
	pc_slot *slot = initialised ? pc_table_get(handle) : NULL;
	int status;

	*written = 0;
	if (slot == NULL) {
		pc_stat[PC_ST_STALE]++;
		return PC_E_NOTFOUND;
	}
	enter();
	status = slot->width == 8 ? pc_w8_name_table(slot->code, dst, cap, written)
	                          : pc_w32_name_table(slot->code, dst, cap, written);
	leave();
	return status;
}


/*** Scanning and substitution (SPEC 3.6, 3.9.4, 3.9.5; windows with the JIT only, section 10) ***/

#define PC_MATCH_ALLOWED (PCRE2_NOTBOL | PCRE2_NOTEOL | PCRE2_NOTEMPTY | PCRE2_NOTEMPTY_ATSTART | PCRE2_NO_JIT \
	| PCRE2_ANCHORED | PCRE2_ENDANCHORED)
/* the substitution options the image may add (SPEC 3.9.5); GLOBAL is the
   engine's (never passed to PCRE2); MATCHED, REPLACEMENT_ONLY and
   OVERFLOW_LENGTH are the plugin's own */
#define PC_SUBST_PCRE2 (PCRE2_SUBSTITUTE_EXTENDED | PCRE2_SUBSTITUTE_UNSET_EMPTY | PCRE2_SUBSTITUTE_UNKNOWN_UNSET \
	| PCRE2_SUBSTITUTE_LITERAL)
#define PC_SUBST_ALLOWED (PCRE2_SUBSTITUTE_GLOBAL | PC_SUBST_PCRE2)

#ifdef PC_TESTING
PC_API uint32_t pc_forced_window;
#endif

/* The limits words of a call (SPEC 3.9.4): 0 = the default (but [3]: 0 = no
   time slice, 0xFFFFFFFF = the default); the heap limit and the JIT stack
   are clamped to the transient budget */
static void
resolveLimits(const uint32_t words[8], pc_limits *out)
{
	uint64_t budgetKiB = transientBudget >> 10;
	uint64_t heap = words[2] != 0 ? words[2] : PC_HEAP_LIMIT_KIB;
	uint64_t stack = words[4] != 0 ? words[4] : PC_JIT_STACK_MAX_KIB;
	uint64_t sliceMs = words[3] == PC_UNSET32 ? PC_TIME_SLICE_MS : words[3];

	out->matchLimit = words[0] != 0 ? words[0] : (uint32_t)PC_MATCH_LIMIT;
	out->depthLimit = words[1] != 0 ? words[1] : (uint32_t)PC_DEPTH_LIMIT;
	out->heapLimitKiB = (uint32_t)(heap > budgetKiB ? budgetKiB : heap);
	if (stack == 0) {
		stack = 8192;	/* Emscripten has no JIT: never used */
	}
	out->jitStackMaxKiB = (uint32_t)(stack > budgetKiB ? budgetKiB : stack);
	out->sliceUs = sliceMs * 1000;
	out->deadline = sliceMs != 0 ? pc_now_us() + out->sliceUs : 0;
	out->noWindows = (words[5] & PC_L_NOWINDOWS) != 0;
}

/* The window size W the image passes back (header [6], state [7]),
   clamped to [1, clamp(L / 1000, 1, 65536)] (SPEC 3.6.1) */
static uint32_t
windowSize(uint32_t in, uint32_t matchLimit)
{
	uint32_t wmax = matchLimit / 1000, w = in != 0 ? in : 1;

	wmax = wmax < 1 ? 1 : wmax > PC_WINDOW_CAP ? PC_WINDOW_CAP : wmax;
	return w > wmax ? wmax : w;
}

/* PCRE2 10.49 reads outside a UTF-8 subject (found by the fuzz lane, WP6;
   reproduced with PCRE2's own API on exact-size heap blocks under ASan):
   _pcre2_was_newline_8 (newline ANY or ANYCRLF, a multiline ^ or
   MATCH_LINE) reads the character before a position whole: it steps back
   over continuation bytes with BACKCHAR, which has no lower bound, then
   reads up to 5 more bytes after the lead byte it reached (GETCHAR).
   PCRE2 checks the UTF only from start - max lookbehind, which does not
   count the character ^ looks at, and MATCH_INVALID_UTF does not check at
   all, so that character can be invalid.  The reads leave the subject
   only when it starts with a continuation byte (read before its first
   byte) or when a lead byte in its last 5 bytes announces more bytes than
   are left (read past its end).  Such a subject (rare: valid UTF-8 does
   neither) is matched in a tracked copy with PC_GUARD zero bytes on each
   side, which stop BACKCHAR and absorb GETCHAR; offsets and answers are
   unchanged.  Whether a subject of a code needs it: */
#define PC_GUARD 8

static int
needsGuard(uint32_t flags, const uint8_t *p, size_t n)
{
	size_t i;

	if (!(flags & PC_S_GUARD) || n == 0) {
		return 0;
	}
	if ((p[0] & 0xC0) == 0x80) {
		return 1;
	}
	for (i = n > 5 ? n - 5 : 0; i < n; i++) {
		uint8_t c = p[i];
		size_t extra = c < 0xC0 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : c < 0xF8 ? 3 : c < 0xFC ? 4 : 5;

		if (i + extra >= n) {
			return 1;
		}
	}
	return 0;
}

/* The guarded copy (its base; the subject is at base + PC_GUARD), or NULL */
static uint8_t *
guardedCopy(const uint8_t *p, size_t n)
{
	uint8_t *g;

	if (n > SIZE_MAX - 2 * PC_GUARD || (g = pc_track_malloc(n + 2 * PC_GUARD, NULL)) == NULL) {
		return NULL;
	}
	memset(g, 0, PC_GUARD);
	memcpy(g + PC_GUARD, p, n);
	memset(g + PC_GUARD + n, 0, PC_GUARD);
	return g;
}

/* A ByteString subject widened for a 32-bit code (SPEC 3.5), or NULL */
static uint32_t *
widen(const uint8_t *bytes, size_t n)
{
	uint32_t *w;
	size_t i;

	if (n > SIZE_MAX / 4 - 1 || (w = pc_track_malloc((n + 1) * 4, NULL)) == NULL) {
		return NULL;
	}
	for (i = 0; i < n; i++) {
		w[i] = bytes[i];
	}
	return w;
}

/* The checks of a scan, in the order of the primitive contract (SPEC
   3.2): 0 and *need (the units the buffer needs), or PC_E_* */
static int
scanCheck(const pc_slot *slot, const pc_text *subject, size_t start, uint32_t options, const uint32_t limits[8],
          uint32_t max, const uint32_t headerIn[12], size_t *need)
{
	*need = 0;
	if (slot == NULL) {
		pc_stat[PC_ST_STALE]++;
		return PC_E_NOTFOUND;
	}
	if ((options & ~(uint32_t)PC_MATCH_ALLOWED) != 0 || (limits[5] & ~(uint32_t)7) != 0
	    || limits[6] != 0 || limits[7] != 0 || max < 1 || max > PC_MAX_MATCHES) {
		return PC_E_OPTION;
	}
	if ((slot->width == 8 && subject->wide) || subject->length > UINT32_MAX - 1
	    || (subject->units == NULL && subject->length != 0)) {
		return PC_E_KIND;
	}
	if (start > subject->length || headerIn[8] > 1) {
		return PC_E_RANGE;
	}
	if ((size_t)max > (SIZE_MAX - PC_HEADER_WORDS) / 2 / slot->pairs) {
		return PC_E_BUFFER;
	}
	*need = PC_HEADER_WORDS + (size_t)max * 2 * slot->pairs;
	return 0;
}

PC_API int
pc_scan_check(int64_t handle, const pc_text *subject, size_t start, uint32_t options, const uint32_t limits[8],
              uint32_t max, const uint32_t headerIn[12], size_t *needUnits)
{
	return scanCheck(initialised ? pc_table_get(handle) : NULL, subject, start, options, limits, max, headerIn,
	                 needUnits);
}

/* A callout of pc_scan_callouts: the image's function runs outside this
   engine call (it may compile or scan: its own engine calls are not nested
   ones), and the per-call state of the engine (the tracker's budget of the
   call) is this scan's again after it */
typedef struct {
	pc_callout_fn fn;
	void *ctx;
} engineCallout;

static int
calloutAround(void *data, const pc_callout *c)
{
	engineCallout *e = data;
	size_t cap = pc_tracker.cap, peak = pc_tracker.peak;
	int refused = pc_tracker.refused, rc;

	leave();
	rc = e->fn(e->ctx, c);
	enter();
	/* a negative answer ends the match with that code, but not one that
	   pcre2_match or this engine answer for something else (agy's review
	   of workflow 5, cbkit A5): no match and partial (not errors: the end
	   would pass for a search that found nothing), and the engine's misuse
	   codes (the plugin would take them for its own failures) */
	if (rc == PCRE2_ERROR_NOMATCH || rc == PCRE2_ERROR_PARTIAL || (rc <= PC_E_NOTFOUND && rc >= PC_E_ALIAS)) {
		rc = PC_ERROR_CALLOUT;
	}
	pc_tracker.cap = cap;
	pc_tracker.peak = peak > pc_tracker.peak ? peak : pc_tracker.peak;
	pc_tracker.refused = refused;
	return rc;
}

static int scanWith(int64_t handle, const pc_text *subject, size_t start, uint32_t options, const uint32_t limits[8],
                    uint32_t max, const uint32_t headerIn[12], uint32_t *buf, size_t bufUnits, engineCallout *callout);

PC_API int
pc_scan(int64_t handle, const pc_text *subject, size_t start, uint32_t options, const uint32_t limits[8],
        uint32_t max, const uint32_t headerIn[12], uint32_t *buf, size_t bufUnits)
{
	return scanWith(handle, subject, start, options, limits, max, headerIn, buf, bufUnits, NULL);
}

PC_API int
pc_scan_callouts(int64_t handle, const pc_text *subject, size_t start, uint32_t options, const uint32_t limits[8],
                 uint32_t max, const uint32_t headerIn[12], uint32_t *buf, size_t bufUnits, pc_callout_fn fn, void *ctx)
{
	engineCallout e;

	if (fn == NULL) {
		return PC_E_OPTION;
	}
	e.fn = fn;
	e.ctx = ctx;
	return scanWith(handle, subject, start, options, limits, max, headerIn, buf, bufUnits, &e);
}

PC_API void *
pc_scratch(size_t bytes)
{
	return malloc(bytes != 0 ? bytes : 1);
}

PC_API int
pc_scratch_fits(size_t bytes)
{
	return (uint64_t)bytes <= transientBudget;
}

PC_API void
pc_scratch_free(void *p)
{
	free(p);
}

PC_API int
pc_callout_enumerate(int64_t handle, uint32_t *out, size_t cap, size_t *count)
{
	pc_slot *slot = initialised ? pc_table_get(handle) : NULL;
	int rc;

	*count = 0;
	if (slot == NULL) {
		pc_stat[PC_ST_STALE]++;
		return PC_E_NOTFOUND;
	}
	enter();
	rc = slot->width == 8 ? pc_w8_callout_enumerate(slot->code, out, cap, count)
	                      : pc_w32_callout_enumerate(slot->code, out, cap, count);
	leave();
	return rc < 0 ? PC_E_INTERNAL : 0;
}

static int
scanWith(int64_t handle, const pc_text *subject, size_t start, uint32_t options, const uint32_t limits[8],
         uint32_t max, const uint32_t headerIn[12], uint32_t *buf, size_t bufUnits, engineCallout *callout)
{
	pc_slot *slot = initialised ? pc_table_get(handle) : NULL;
	pc_slot copy;
	pcBusy busy;
	pc_scan_args args;
	pc_scan_out out;
	pc_limits lim;
	uint32_t *widened = NULL;
	uint8_t *guarded = NULL;
	uint64_t t0;
	size_t liveBefore, need;
	int status;

	if ((status = scanCheck(slot, subject, start, options, limits, max, headerIn, &need)) != 0) {
		return status;
	}
	if (bufUnits < need) {
		return PC_E_BUFFER;
	}
	if (callout != NULL) {
		/* the callouts may move the table or free the code (busyCodes):
		   this scan reads a copy, and its code stays until it returns (a
		   scan with callouts never writes its slot: no BIGSTACK) */
		copy = *slot;
		slot = &copy;
		busyBegin(&busy, copy.code);
	}
	enter();
	t0 = pc_now_us();
	pc_stat[PC_ST_CALLS]++;
	resolveLimits(limits, &lim);
	memset(&args, 0, sizeof args);
	args.subject = subject->units;
	args.length = subject->length;
	args.start = start;
	args.options = options;
	args.noJit = (limits[5] & PC_L_NOJIT) || jitState != PC_JIT_WORKS;
	args.window = windowSize(headerIn[6], lim.matchLimit);
	args.max = max;
	args.records = buf + PC_HEADER_WORDS;
	if (callout != NULL) {
		args.callout = calloutAround;
		args.calloutCtx = callout;
		lim.noWindows = 1;	/* DC-32: a retried window would run callouts twice */
	}
	/* the validated flag: a read-only subject already checked by an
	   earlier call, starting on a character boundary (SPEC 3.9.4) */
	args.validated = (limits[5] & PC_L_VALIDATED) && (slot->flags & PC_S_UTF) && subject->readOnly
	              && (slot->mode != PC_MODE_UTF8 || start == subject->length
	                  || (((const uint8_t *)subject->units)[start] & 0xC0) != 0x80);
	liveBefore = pc_tracker.live;
	pc_track_begin(transientBudget);
	memset(&out, 0, sizeof out);
	out.next = start;
	out.window = args.window;
	if (slot->width == 32 && !subject->wide) {
		pc_stat[PC_ST_WIDENED]++;
		if (subject->length != 0 && (widened = widen(subject->units, subject->length)) == NULL) {
			out.flags |= PC_H_WIDENED | PC_H_BUDGET;
			pc_stat[PC_ST_BUDGET_REFUSALS]++;
			status = PCRE2_ERROR_NOMEMORY;
			goto done;
		}
		args.subject = widened;
	}
	if (needsGuard(slot->flags, subject->units, subject->length)) {
		if ((guarded = guardedCopy(subject->units, subject->length)) == NULL) {
			out.flags |= PC_H_BUDGET;
			pc_stat[PC_ST_BUDGET_REFUSALS]++;
			status = PCRE2_ERROR_NOMEMORY;
			goto done;
		}
		args.subject = guarded + PC_GUARD;
	}
	status = slot->width == 8 ? pc_w8_scan(slot, &args, &lim, &out) : pc_w32_scan(slot, &args, &lim, &out);
	if (out.flags & PC_H_BUDGET) {
		pc_stat[PC_ST_BUDGET_REFUSALS]++;
	}
	if (slot->width == 32 && !subject->wide) {
		out.flags |= PC_H_WIDENED;
	}
done:
	pc_track_free(guarded, NULL);
	pc_track_free(widened, NULL);
	notePeak(liveBefore);
	pc_track_end();
	if (args.validated) {
		out.flags |= PC_H_VALIDATED;
	}
	pc_stat[PC_ST_MATCHES] += out.count;
	pc_stat[PC_ST_INCOMPLETE] += status == PC_INCOMPLETE;
	buf[0] = out.count;
	buf[1] = (uint32_t)out.next;
	buf[2] = out.nextOptions;
	buf[3] = slot->pairs;
	buf[4] = out.flags;
	buf[5] = (uint32_t)(out.errorOffset > UINT32_MAX ? UINT32_MAX : out.errorOffset);
	buf[6] = out.window;
	{
		uint64_t elapsed = pc_now_us() - t0;

		buf[7] = elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed;
	}
	buf[8] = 0;	/* the resume flag: reserved, always 0 (SPEC section 10) */
	buf[9] = out.retries;
	buf[10] = buf[11] = 0;
	if (callout != NULL) {
		busyEnd(&busy);
	}
	leave();
	return status;
}


/* The state words of a substitution, checked before anything is written
   (SPEC 3.9.5, S-M5): 0 or PC_E_RANGE */
static int
checkState(const uint32_t in[12], size_t length, size_t destUnits)
{
	if (in[2] > in[0] || in[0] > length || in[3] > destUnits
	    || (in[1] != 0 && in[1] != PCRE2_NOTEMPTY_ATSTART) || in[9] > 1 || in[10] > 1
	    || in[4] > length + 1 || in[7] > PC_WINDOW_CAP) {
		return PC_E_RANGE;
	}
	return 0;
}

/* The checks of a substitution, in the order of the primitive contract
   (SPEC 3.2): 0 or PC_E_* */
static int
substituteCheck(const pc_slot *slot, const pc_text *subject, const pc_text *repl, uint32_t options,
                const uint32_t limits[8], size_t destUnits, const uint32_t in[12])
{
	if (slot == NULL) {
		pc_stat[PC_ST_STALE]++;
		return PC_E_NOTFOUND;
	}
	if ((options & ~(uint32_t)(PC_MATCH_ALLOWED | PC_SUBST_ALLOWED)) != 0 || (limits[5] & ~(uint32_t)7) != 0
	    || limits[6] != 0 || limits[7] != 0) {
		return PC_E_OPTION;
	}
	if ((slot->width == 8 && (subject->wide || repl->wide)) || subject->length > UINT32_MAX - 1
	    || repl->length > UINT32_MAX - 1 || (subject->units == NULL && subject->length != 0)
	    || (repl->units == NULL && repl->length != 0)) {
		return PC_E_KIND;
	}
	return checkState(in, subject->length, destUnits);
}

PC_API int
pc_substitute_check(int64_t handle, const pc_text *subject, const pc_text *repl, uint32_t options,
                    const uint32_t limits[8], size_t destUnits, const uint32_t stateIn[12])
{
	uint32_t in[PC_STATE_WORDS];

	memcpy(in, stateIn, sizeof in);
	return substituteCheck(initialised ? pc_table_get(handle) : NULL, subject, repl, options, limits, destUnits,
	                       in);
}

PC_API int
pc_substitute(int64_t handle, const pc_text *subject, const pc_text *repl, uint32_t options,
              const uint32_t limits[8], void *dest, size_t destUnits, const uint32_t stateIn[12],
              uint32_t stateOut[12])
{
	pc_slot *slot = initialised ? pc_table_get(handle) : NULL;
	uint32_t in[PC_STATE_WORDS];
	pc_subst_args args;
	pc_subst_state st;
	pc_limits lim;
	uint32_t *widenedSubject = NULL, *widenedReplacement = NULL;
	uint8_t *guarded = NULL;
	size_t liveBefore, count0;
	uint64_t t0;
	int status;

	if (dest == NULL && destUnits != 0) {
		return PC_E_KIND;
	}
	memcpy(in, stateIn, sizeof in);	/* every input word is read before anything is written */
	if ((status = substituteCheck(slot, subject, repl, options, limits, destUnits, in)) != 0) {
		return status;
	}
	enter();
	t0 = pc_now_us();
	pc_stat[PC_ST_CALLS]++;
	resolveLimits(limits, &lim);
	memset(&args, 0, sizeof args);
	args.subject = subject->units;
	args.length = subject->length;
	args.replacement = repl->units;
	args.replacementLength = repl->length;
	args.dest = dest;
	args.destUnits = destUnits;
	args.options = options & PC_MATCH_ALLOWED & ~(uint32_t)PCRE2_NOTEMPTY_ATSTART;
	args.sflags = options & PC_SUBST_PCRE2;
	args.global = (options & PCRE2_SUBSTITUTE_GLOBAL) != 0;
	args.noJit = (limits[5] & PC_L_NOJIT) || jitState != PC_JIT_WORKS;
	args.validated = (limits[5] & PC_L_VALIDATED) && (slot->flags & PC_S_UTF) && subject->readOnly
	              && (slot->mode != PC_MODE_UTF8 || in[0] == subject->length
	                  || (((const uint8_t *)subject->units)[in[0]] & 0xC0) != 0x80);
	memset(&st, 0, sizeof st);
	st.next = in[0];
	/* NOTEMPTY_ATSTART: the state's, or the image's at the operation's
	   start only: the first call, the only one with [7] = 0 (every call
	   answers W >= 1).  The image passes the same options to every call,
	   so after OVERFLOW or INCOMPLETE the option word's flag must not apply
	   again at the resume point (c-engine-4) */
	st.nextOptions = in[1] | (in[7] == 0 ? options & PCRE2_NOTEMPTY_ATSTART : 0);
	st.copiedUpTo = in[2];
	st.written = in[3];
	st.count = count0 = in[4];
	st.window = windowSize(in[7], lim.matchLimit);
	st.phase = in[9];
	liveBefore = pc_tracker.live;
	pc_track_begin(transientBudget);
	if (slot->width == 32 && (!subject->wide || !repl->wide)) {
		if (!subject->wide) {
			pc_stat[PC_ST_WIDENED]++;
			st.flags |= PC_H_WIDENED;
			if (subject->length != 0 && (widenedSubject = widen(subject->units, subject->length)) == NULL) {
				goto refused;
			}
			args.subject = widenedSubject;
		}
		if (!repl->wide) {
			if (repl->length != 0 && (widenedReplacement = widen(repl->units, repl->length)) == NULL) {
				goto refused;
			}
			args.replacement = widenedReplacement;
		}
	}
	if (needsGuard(slot->flags, subject->units, subject->length)) {
		if ((guarded = guardedCopy(subject->units, subject->length)) == NULL) {
			goto refused;
		}
		args.subject = guarded + PC_GUARD;
	}
	status = slot->width == 8 ? pc_w8_substitute(slot, &args, &lim, &st) : pc_w32_substitute(slot, &args, &lim, &st);
	if (st.flags & PC_H_BUDGET) {
		pc_stat[PC_ST_BUDGET_REFUSALS]++;
	}
	goto done;
refused:
	st.flags |= PC_H_BUDGET;
	pc_stat[PC_ST_BUDGET_REFUSALS]++;
	status = PCRE2_ERROR_NOMEMORY;
done:
	pc_track_free(guarded, NULL);
	pc_track_free(widenedReplacement, NULL);
	pc_track_free(widenedSubject, NULL);
	notePeak(liveBefore);
	pc_track_end();
	if (args.validated) {
		st.flags |= PC_H_VALIDATED;
	}
	pc_stat[PC_ST_MATCHES] += st.count - count0;
	pc_stat[PC_ST_INCOMPLETE] += status == PC_INCOMPLETE;
	stateOut[0] = (uint32_t)st.next;
	stateOut[1] = st.nextOptions;
	stateOut[2] = (uint32_t)st.copiedUpTo;
	stateOut[3] = (uint32_t)st.written;
	stateOut[4] = (uint32_t)st.count;
	stateOut[5] = status == PC_FULL ? saturate32(st.needed) : 0;
	stateOut[6] = saturate32(st.replError);
	stateOut[7] = st.window;
	stateOut[8] = st.flags;
	stateOut[9] = st.phase;
	stateOut[10] = 0;	/* the resume flag: reserved, always 0 (SPEC section 10) */
	{
		/* the elapsed microseconds of the call, as the scan header's [7]:
		   the image sums them for its timeout (the monotonic clock) */
		uint64_t elapsed = pc_now_us() - t0;

		stateOut[11] = elapsed > UINT32_MAX ? UINT32_MAX : (uint32_t)elapsed;
	}
	leave();
	return status;
}

/*** Messages and UTF-8 ***/

PC_API int
pc_error_message(int code, char *buf, size_t cap)
{
	int n;

	if (cap == 0) {
		return -1;
	}
	buf[0] = 0;
	/* the texts are ASCII and the codes shared by every width */
	n = pcre2_get_error_message_8(code, (PCRE2_UCHAR8 *)buf, cap);
	if (n == PCRE2_ERROR_NOMEMORY) {
		return (int)strlen(buf);	/* truncated to cap - 1 characters */
	}
	if (n < 0) {
		buf[0] = 0;
		return -1;
	}
	return n;
}

/* The length of the valid UTF-8 sequence that starts p[0] (1 to 4), or 0
   when p[0] does not start one within left bytes: shortest form, no
   surrogate, at most U+10FFFF (PCRE2's definition).  The characters of
   pc_utf8_count and pc_utf8_skip are those sequences and every byte that
   does not start one, the characters of pcre2.st's PCRE2Utf8 class>>decode:
   (one U+FFFD each), so that the character intervals of an invalid subject
   matched with MATCH_INVALID_UTF index its decoded String (smalltalk-8). */
static size_t
utf8Sequence(const uint8_t *p, size_t left)
{
	uint8_t c = p[0];
	size_t extra, k;
	uint32_t v;

	if (c < 0x80) {
		return 1;
	}
	if (c < 0xC2 || c > 0xF4) {
		return 0;
	}
	extra = c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
	if (extra >= left) {
		return 0;
	}
	v = c & (0x3Fu >> extra);
	for (k = 1; k <= extra; k++) {
		if ((p[k] & 0xC0) != 0x80) {
			return 0;
		}
		v = v << 6 | (p[k] & 0x3Fu);
	}
	if ((extra == 2 && (v < 0x800 || (v >= 0xD800 && v <= 0xDFFF))) || (extra == 3 && (v < 0x10000 || v > 0x10FFFF))) {
		return 0;
	}
	return extra + 1;
}

PC_API size_t
pc_utf8_count(const uint8_t *p, size_t n)
{
	size_t count = 0, i = 0;

	while (i < n) {
		size_t len = utf8Sequence(p + i, n - i);

		i += len != 0 ? len : 1;
		count++;
	}
	return count;
}

PC_API size_t
pc_utf8_skip(const uint8_t *p, size_t n, size_t from, size_t count)
{
	size_t i = from;

	if (i > n) {
		return n;
	}
	while (count > 0 && i < n) {
		size_t len = utf8Sequence(p + i, n - i);

		i += len != 0 ? len : 1;
		count--;
	}
	return i;
}


#ifdef PC_TESTING

PC_API void
pc_test_force_jit_state(int state)
{
	if (!initialised) {
		pc_init(0);
	}
	jitState = state < 0 ? probedJitState : (uint32_t)state;
}

PC_API uint32_t
pc_test_reentrancy_check(void)
{
	return nested;
}

PC_API void
pc_test_set_parens_cap(uint32_t cap)
{
	parensCap = cap == 0 ? (uint32_t)PC_PARENS_CAP : cap;
}

PC_API size_t
pc_test_tracker_live(void)
{
	return pc_tracker.live;
}

PC_API void
pc_test_release_caches(void)
{
	pc_w8_release_caches();
	pc_w32_release_caches();
}

PC_API void
pc_test_refuse_allocations(size_t n)
{
	pc_tracker.refuseIn = n;
}

PC_API void
pc_test_force_window(uint32_t w)
{
	pc_forced_window = w;
}

#endif /* PC_TESTING */
