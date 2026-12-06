/* pcWidth.inc -- the width-generic part of the PCRE2Plugin's engine, written
 * once with PCRE2's generic names (pcre2_compile, pcre2_code, PCRE2_SPTR,
 * ...) and compiled twice: by pcWidth8.c (PCRE2_CODE_UNIT_WIDTH 8, the
 * functions pc_w8_*) and by pcWidth32.c (PCRE2_CODE_UNIT_WIDTH 32,
 * pc_w32_*).  It uses PCRE2's public API only (pcre2.h, included by those
 * two files before this one); no plugin file includes pcre2_internal.h.
 *
 * Per width it keeps one general context (on the tracking allocator), one
 * compile context and one match context, set again on every call from the
 * caller's words: there are no context handles.
 *
 * The including file defines PC_W (8 or 32) and PC_WFN(name), which names
 * this width's version of an engine function.
 */

#include <string.h>

static pcre2_general_context *gctx;
static pcre2_compile_context *cctx;
static pcre2_match_context *mctx;
static pcre2_match_data *md;		/* cached; recreated for more pairs or after a big call */
static uint32_t mdPairs;
static pcre2_jit_stack *jitStack;	/* created at the first JIT_STACKLIMIT (SPEC 3.7) */
static uint32_t jitStackMaxKiB;

PC_API int
PC_WFN(init)(void)
{
	if (gctx == NULL) {
		gctx = pcre2_general_context_create(pc_track_malloc, pc_track_free, NULL);
	}
	if (gctx != NULL && cctx == NULL) {
		cctx = pcre2_compile_context_create(gctx);
	}
	if (gctx != NULL && mctx == NULL) {
		mctx = pcre2_match_context_create(gctx);
	}
	return gctx != NULL && cctx != NULL && mctx != NULL ? 0 : -1;
}

PC_API void
PC_WFN(release_caches)(void)
{
	pcre2_match_data_free(md);
	md = NULL;
	mdPairs = 0;
	if (jitStack != NULL) {
		pcre2_jit_stack_free(jitStack);
		jitStack = NULL;
		jitStackMaxKiB = 0;
	}
}

PC_API void
PC_WFN(shutdown)(void)
{
	PC_WFN(release_caches)();
	pcre2_match_context_free(mctx);
	pcre2_compile_context_free(cctx);
	pcre2_general_context_free(gctx);
	mctx = NULL;
	cctx = NULL;
	gctx = NULL;
}

/* PCRE2_INFO_* answering a uint32_t; 0 when PCRE2 refuses */
static uint32_t
info32(const pcre2_code *code, uint32_t what)
{
	uint32_t value = 0;

	if (pcre2_pattern_info(code, what, &value) != 0) {
		value = 0;
	}
	return value;
}

static size_t
infoSize(const pcre2_code *code, uint32_t what)
{
	size_t value = 0;

	if (pcre2_pattern_info(code, what, &value) != 0) {
		value = 0;
	}
	return value;
}

PC_API void
PC_WFN(compile)(const void *units, size_t length, const pc_cargs *args, pc_cresult *out)
{
	static const PCRE2_UCHAR empty[1] = { 0 };
	pcre2_code *code;
	PCRE2_SIZE errorOffset = 0;
	int errorCode = 0;

	memset(out, 0, sizeof *out);
	if (PC_WFN(init)() != 0) {
		out->error = PCRE2_ERROR_HEAP_FAILED;
		return;
	}
	/* the context words of this call only: every setting is set again */
	pcre2_set_newline(cctx, args->newline);
	pcre2_set_bsr(cctx, args->bsr);
	pcre2_set_max_pattern_length(cctx, args->maxLength);
	pcre2_set_max_pattern_compiled_length(cctx, args->maxCompiled);
	pcre2_set_parens_nest_limit(cctx, args->parens);
	pcre2_set_compile_extra_options(cctx, args->extra);
	pcre2_set_compile_recursion_guard(cctx, pc_stack_guard, NULL);
	code = pcre2_compile(length != 0 ? (PCRE2_SPTR)units : empty, length, args->options,
	                     &errorCode, &errorOffset, cctx);
	if (code == NULL) {
		out->error = errorCode;
		out->errorOffset = errorOffset;
		return;
	}
	if (args->jit) {
		uint32_t jitOptions = PCRE2_JIT_COMPLETE;

		if (args->options & PCRE2_MATCH_INVALID_UTF) {
			jitOptions |= PCRE2_JIT_INVALID_UTF;
		}
		out->jitCalled = 1;
		out->jitRc = pcre2_jit_compile(code, jitOptions);
		PC_JIT_EXEC_MODE();
		out->jitSize = infoSize(code, PCRE2_INFO_JITSIZE);
	}
	out->code = code;
	out->size = infoSize(code, PCRE2_INFO_SIZE);
	out->captures = info32(code, PCRE2_INFO_CAPTURECOUNT);
	out->nameCount = info32(code, PCRE2_INFO_NAMECOUNT);
	out->nameEntrySize = info32(code, PCRE2_INFO_NAMEENTRYSIZE);
	out->allOptions = info32(code, PCRE2_INFO_ALLOPTIONS);
	out->extraOptions = info32(code, PCRE2_INFO_EXTRAOPTIONS);
	out->backrefMax = info32(code, PCRE2_INFO_BACKREFMAX);
	out->minLength = info32(code, PCRE2_INFO_MINLENGTH);
	{
		int empty32 = 0;

		if (pcre2_pattern_info(code, PCRE2_INFO_MATCHEMPTY, &empty32) != 0) {
			empty32 = 0;
		}
		out->matchEmpty = empty32 != 0;
	}
	out->maxLookbehind = info32(code, PCRE2_INFO_MAXLOOKBEHIND);
	out->newline = info32(code, PCRE2_INFO_NEWLINE);
	out->hasCrOrLf = info32(code, PCRE2_INFO_HASCRORLF);
	out->firstCodeType = info32(code, PCRE2_INFO_FIRSTCODETYPE);
}

PC_API void
PC_WFN(free)(void *code)
{
	pcre2_code_free((pcre2_code *)code);	/* frees its JIT code too */
	PC_JIT_EXEC_MODE();
}

PC_API void
PC_WFN(free_unused_jit)(void)
{
	pcre2_jit_free_unused_memory(NULL);
	PC_JIT_EXEC_MODE();
}

/*** Scanning and substitution: one loop (SPEC 3.6, 3.6.1 and section 10) ***/

/* The width's JIT stack with the maximum of this call: created, or freed and
   created again when the maximum changed.  1, or 0 when it could not be. */
static int
ensureJitStack(uint32_t maxKiB)
{
	size_t max = (size_t)maxKiB << 10;
	size_t start = max < PC_JIT_STACK_START ? max : PC_JIT_STACK_START;

	if (jitStack != NULL && jitStackMaxKiB == maxKiB) {
		return 1;
	}
	if (jitStack != NULL) {
		pcre2_jit_stack_free(jitStack);
		jitStack = NULL;
	}
	jitStack = pcre2_jit_stack_create(start, max, gctx);
	jitStackMaxKiB = jitStack != NULL ? maxKiB : 0;
	return jitStack != NULL;
}

static int
isUtfError(int rc)
{
	return rc <= PCRE2_ERROR_UTF8_ERR1 && rc >= PCRE2_ERROR_UTF32_ERR2;
}

/* The cached match data, with room for pairs: 0, or PCRE2_ERROR_NOMEMORY */
static int
ensureMatchData(uint32_t pairs, uint32_t *flags)
{
	if (md != NULL && mdPairs >= pairs) {
		return 0;
	}
	pcre2_match_data_free(md);
	mdPairs = 0;
	if ((md = pcre2_match_data_create(pairs, gctx)) == NULL) {
		*flags |= pc_tracker.refused ? PC_H_BUDGET : 0;
		return PCRE2_ERROR_NOMEMORY;
	}
	mdPairs = pairs;
	return 0;
}

/* What a sink tells the loop after a match */
enum {
	SINK_NEXT,              /* go on with pcre2_next_match */
	SINK_FULL_AFTER,        /* the scan buffer is full: advance, then FULL */
	SINK_DONE_AFTER,        /* the first substitution only: advance, then END */
	SINK_STOP_HERE          /* the destination is full: FULL, resuming at this match's start */
};

typedef struct iter iter;
/* consumes the match of md: SINK_*, or a negative status */
typedef int (*sinkFn)(iter *it, int rc);

struct iter {
	pc_slot *slot;
	const pc_limits *limits;
	PCRE2_SPTR subject;
	size_t length;
	size_t pos;             /* in: the start; out: where the next call starts */
	uint32_t base;          /* the image's options but NOTEMPTY_ATSTART: every pcre2_match gets them */
	uint32_t again;         /* in/out: 0 or PCRE2_NOTEMPTY_ATSTART, as pcre2_next_match sets it */
	uint32_t utfCheck;      /* PCRE2_NO_UTF_CHECK once this call's subject is checked */
	uint32_t noJit;         /* PCRE2_NO_JIT: the image's, or after the interpreter fallback */
	uint32_t window;        /* in/out: W */
	uint32_t retries;       /* out: windows retried with W / 2 */
	uint32_t flags;         /* out: PC_H_* */
	size_t errorOffset;     /* out: UTF errors */
	uint32_t word;          /* the option word of the last pcre2_match (the sink's pcre2_substitute needs it) */
	sinkFn sink;
	void *data;
	pcre2_match_context *mctx;	/* the width's (mctx), or a scan with callouts' own */
	pcre2_match_data *md;		/* the width's (md), or a scan with callouts' own */
	pcre2_jit_stack *ownStack;	/* a scan with callouts: its own JIT stack (NULL: PCRE2's machine stack) */
	int callouts;			/* a scan with callouts: never windowed (DC-32) */
};

static uint32_t
windowMax(uint32_t matchLimit)
{
	uint32_t wmax = matchLimit / 1000;

	return wmax < 1 ? 1 : wmax > PC_WINDOW_CAP ? PC_WINDOW_CAP : wmax;
}

static int
deadlinePassed(const pc_limits *limits)
{
	return limits->deadline != 0 && pc_now_us() >= limits->deadline;
}

/* Whether the unit at i is the CR, or the LF, of a CR LF pair */
static int
crOfPair(PCRE2_SPTR subject, size_t length, size_t i)
{
	return i + 1 < length && subject[i] == 0x0D && subject[i + 1] == 0x0A;
}

static int
lfOfPair(PCRE2_SPTR subject, size_t i)
{
	return i > 0 && subject[i] == 0x0A && subject[i - 1] == 0x0D;
}

/* The last start position of the window [pos, pos + W - 1], clamped to the
 * subject, then moved so that the window ends where PCRE2's own bumpalong
 * would pass the same way; *next is the start of the next window:
 *   - never inside a UTF-8 character (mode 1): the continuation bytes after
 *     the limit join the window (with MATCH_INVALID_UTF the JIT can start
 *     an empty match on a stray continuation byte, so they are not skipped);
 *   - never on the LF of a CR LF pair, and the next window never starts on
 *     that LF.  PCRE2 never starts between a CR and a LF after a failed
 *     attempt at the CR when the newline is CRLF, ANY or ANYCRLF and the
 *     pattern has no explicit CR or LF (pcre2_match.c:8046-8053, the JIT's
 *     mainloop the same), but it does start at a LF that its start-of-match
 *     optimisation finds (a class such as [\x00-\x0c]): only PCRE2 knows
 *     which.  The JIT also answers a wrong empty line start between the CR
 *     and the LF when the offset limit is the LF ((?m)^ with ANYCRLF on
 *     "a\r\nb" from 1 with the limit 2 matches at 2).  So a limit on the
 *     CR of a pair (or on its LF: moved back to the CR) after pos ends the
 *     window before the CR, and the next window starts on the CR, where
 *     pcre2_match makes the same choice for the LF as the unwindowed call.
 *     When the unit before the CR is the LF of an earlier pair, the window
 *     ends on the CR itself and the next one starts on it again (one
 *     position tried twice: it failed in this window, so it fails again,
 *     and pcre2_match then skips the LF as above).  Only a window that
 *     starts on the CR (or LF) of a pair takes the pair and the position
 *     after it, so a run of CR LF pairs no longer joins one window: every
 *     window tries at most W + 1 positions (c-engine-1).
 * A run of stray continuation bytes (MATCH_INVALID_UTF) still joins one
 * window, but an invalid sequence matches no pattern item, so an attempt
 * there can only consume nothing: it is not the costly position of a ReDoS.
 * Each step moves by one unit: at most O(window + a run of continuation
 * bytes) per window. */
static size_t
windowLimit(PCRE2_SPTR subject, size_t length, size_t pos, uint32_t w, int utf8, size_t *next)
{
	size_t limit = length - pos <= (size_t)w - 1 ? length : pos + w - 1;

	while (limit < length) {
		if (utf8 && limit + 1 < length && (subject[limit + 1] & 0xC0) == 0x80) {
			limit++;	/* the next unit continues a character */
		} else if (crOfPair(subject, length, limit)) {
			if (limit > pos) {
				*next = limit;	/* the next window starts on this CR */
				return lfOfPair(subject, limit - 1) ? limit : limit - 1;
			}
			limit++;	/* the window starts on the CR: on to its LF */
		} else if (lfOfPair(subject, limit)) {
			if (limit - 1 > pos) {
				limit--;	/* back to the CR, after pos: the window ends before it */
			} else {
				limit++;	/* the window starts on the CR or on this LF: the position after the LF joins */
			}
		} else {
			break;
		}
	}
	*next = limit + 1;
	return limit;
}

/* The scan loop of scanning and substitution (pc_iterate of SPEC 3.6, with
 * the windows of 3.6.1 for JIT code only, section 10).
 *
 * Every pcre2_match passes the image's own options (NOTBOL, NOTEOL,
 * NOTEMPTY, NO_JIT, ANCHORED, ENDANCHORED); only NOTEMPTY_ATSTART changes,
 * as pcre2_next_match sets it.  A JIT_STACKLIMIT is retried once with the
 * width's JIT stack (the code is flagged PC_S_BIGSTACK for good), then with
 * the interpreter for the rest of the call.  In the UTF modes the first
 * pcre2_match checks the subject (from start - max lookbehind to the end),
 * later ones of the same call pass NO_UTF_CHECK.  The match data is used
 * only after a pcre2_match of this call (rule R11).
 *
 * Windows: a call is windowed when the code has JIT code and is windowable
 * (not PC_S_NOWINDOW), the call has a time slice (or a test forces windows),
 * no NO_JIT, no match-time ANCHORED/ENDANCHORED (which make pcre2_match
 * interpret) and no PC_L_NOWINDOWS; it stops being windowed at the
 * interpreter fallback.  A window tries the start positions [pos, limit]
 * (pcre2_set_offset_limit; the JIT clamps its start-of-match fast-forward
 * to it, the interpreter would not: hence JIT only) with the match limit
 * L / W, so that the window costs at most about one position at L; a
 * MATCHLIMIT there means nothing matched before the failing position, and
 * the window is tried again from pos with W / 2 (at W = 1 the limit is L
 * and a MATCHLIMIT is final, as unwindowed).  A window without a match
 * moves pos to the next window's start (past its limit, or onto the CR
 * of the CR LF pair that ends it: windowLimit) and adapts W to the time it
 * took: doubled under a quarter of the time slice, halved over half of it,
 * within [1, Wmax].
 * Answers are those of the unwindowed loop.  The call ends INCOMPLETE when
 * the deadline has passed after a match or a window.
 *
 * Answers PC_END, PC_FULL, PC_INCOMPLETE, a negative PCRE2 code, or
 * PC_E_INTERNAL (a plugin bug found by a sink). */
static int
iterate(iter *it)
{
	pc_slot *slot = it->slot;
	const pc_limits *limits = it->limits;
	pcre2_code *code = (pcre2_code *)slot->code;
	uint32_t matchLimit = limits->matchLimit, wmax = windowMax(matchLimit), forced = PC_FORCED_WINDOW;
	uint32_t w = it->window == 0 ? 1 : it->window > wmax ? wmax : it->window;
	int utf = (slot->flags & PC_S_UTF) != 0, utf8 = slot->mode == PC_MODE_UTF8;
	int jitRuns = (slot->flags & PC_S_JIT) && !it->noJit && !(it->base & (PCRE2_ANCHORED | PCRE2_ENDANCHORED));
	int windowed = jitRuns && !(slot->flags & PC_S_NOWINDOW) && !limits->noWindows && !it->callouts
	               && (limits->sliceUs != 0 || forced != 0);
	pcre2_match_context *mctx = it->mctx;	/* (the width's, or the scan's own: it shadows the static) */
	pcre2_match_data *md = it->md;
	int status;

	if (forced != 0) {
		w = forced > wmax ? wmax : forced;
	}
	pcre2_set_depth_limit(mctx, limits->depthLimit);
	pcre2_set_heap_limit(mctx, limits->heapLimitKiB);
	if (it->callouts) {
		pcre2_jit_stack_assign(mctx, NULL, it->ownStack);	/* its own, or PCRE2's machine stack */
	} else if ((slot->flags & PC_S_BIGSTACK) && ensureJitStack(limits->jitStackMaxKiB)) {
		pcre2_jit_stack_assign(mctx, NULL, jitStack);
	} else {
		pcre2_jit_stack_assign(mctx, NULL, NULL);	/* PCRE2's 32 KiB machine stack */
	}
	for (;;) {
		size_t limit = it->length, next = it->length + 1;
		uint64_t t0 = 0;
		int rc, r;

		if (windowed) {
			limit = windowLimit(it->subject, it->length, it->pos, w, utf8, &next);
			pcre2_set_offset_limit(mctx, limit);
			pcre2_set_match_limit(mctx, w == 1 ? matchLimit : matchLimit / w);
			it->flags |= PC_H_WINDOWS;
			t0 = pc_now_us();
		} else {
			pcre2_set_offset_limit(mctx, PCRE2_UNSET);
			pcre2_set_match_limit(mctx, matchLimit);
		}
		if (jitRuns && !it->noJit) {
			it->flags |= PC_H_JIT;
		}
		it->word = it->base | it->again | it->utfCheck | it->noJit;
		rc = pcre2_match(code, it->subject, it->length, it->pos, it->word, md, mctx);
		if (rc == PCRE2_ERROR_JIT_STACKLIMIT && !it->callouts && !(slot->flags & PC_S_BIGSTACK)
		    && ensureJitStack(limits->jitStackMaxKiB)) {
			slot->flags |= PC_S_BIGSTACK;
			pcre2_jit_stack_assign(mctx, NULL, jitStack);
			it->flags |= PC_H_JITSTACK;
			pc_stat[PC_ST_JIT_STACK_RETRIES]++;
			rc = pcre2_match(code, it->subject, it->length, it->pos, it->word, md, mctx);
		}
		if (rc == PCRE2_ERROR_JIT_STACKLIMIT) {
			/* the interpreter, for the rest of the call, unwindowed: no
			   start position before the failing one matched */
			it->noJit = PCRE2_NO_JIT;
			it->flags |= PC_H_FALLBACK;
			pc_stat[PC_ST_FALLBACKS]++;
			if (windowed) {
				windowed = 0;
				limit = it->length;
				pcre2_set_offset_limit(mctx, PCRE2_UNSET);
				pcre2_set_match_limit(mctx, matchLimit);
			}
			it->word = it->base | it->again | it->utfCheck | it->noJit;
			rc = pcre2_match(code, it->subject, it->length, it->pos, it->word, md, mctx);
		}
		if (utf && !isUtfError(rc) && rc != PCRE2_ERROR_BADUTFOFFSET) {
			it->utfCheck = PCRE2_NO_UTF_CHECK;	/* this call's subject is valid from start - lookbehind */
		}
		if (rc == PCRE2_ERROR_MATCHLIMIT && windowed && w > 1) {
			/* nothing matched before the failing position: the same window
			   start, half the positions, twice the limit per position */
			w /= 2;
			it->retries++;
			pc_stat[PC_ST_WINDOW_RETRIES]++;
			if (deadlinePassed(limits)) {
				status = PC_INCOMPLETE;
				break;
			}
			continue;
		}
		if (rc == PCRE2_ERROR_NOMATCH) {
			if (windowed && limit < it->length) {
				uint64_t spent = pc_now_us() - t0;

				it->pos = next;
				it->again = 0;
				if (forced == 0) {
					if (spent < limits->sliceUs / 4) {
						w = w > wmax / 2 ? wmax : 2 * w;
					} else if (spent > limits->sliceUs / 2 && w > 1) {
						w /= 2;
					}
				}
				if (deadlinePassed(limits)) {
					status = PC_INCOMPLETE;
					break;
				}
				continue;
			}
			status = PC_END;
			break;
		}
		if (rc < 0) {
			if (isUtfError(rc)) {
				it->errorOffset = pcre2_get_startchar(md);
			}
			if (rc == PCRE2_ERROR_NOMEMORY && pc_tracker.refused) {
				it->flags |= PC_H_BUDGET;
			}
			if (rc == PCRE2_ERROR_BADOFFSETLIMIT) {
				pc_stat[PC_ST_BUGS]++;	/* every code has USE_OFFSET_LIMIT */
			}
			status = rc;
			break;
		}
		r = it->sink(it, rc);
		if (r < 0) {
			status = r;
			break;
		}
		if (r == SINK_STOP_HERE) {
			status = PC_FULL;
			break;
		}
		if (!pcre2_next_match(md, &it->pos, &it->again)) {
			status = PC_END;
			break;
		}
		if (r == SINK_FULL_AFTER) {
			status = PC_FULL;
			break;
		}
		if (r == SINK_DONE_AFTER) {
			status = PC_END;
			break;
		}
		if (deadlinePassed(limits)) {
			status = PC_INCOMPLETE;
			break;
		}
	}
	it->window = w;
	return status;
}

/* frames hygiene: the heap frames of a big match are not kept */
static void
afterCall(void)
{
	if (md != NULL && pcre2_get_match_data_heapframes_size(md) > PC_FRAMES_KEEP) {
		PC_WFN(release_caches)();
	}
}

typedef struct {
	uint32_t *records;
	uint32_t max;
	uint32_t count;
} scanSinkData;

/* scanning: the match's pairs into the next record */
static int
scanSink(iter *it, int rc)
{
	scanSinkData *d = it->data;
	PCRE2_SIZE *ovector = pcre2_get_ovector_pointer(it->md);
	uint32_t pairs = it->slot->pairs, i;
	uint32_t *record = d->records + (size_t)d->count * pairs * 2;

	for (i = 0; i < 2 * pairs; i += 2) {
		if (i >= 2 * (uint32_t)rc || ovector[i] == PCRE2_UNSET) {
			record[i] = record[i + 1] = PC_UNSET32;
		} else if (ovector[i] > ovector[i + 1] || ovector[i + 1] > it->length) {
			pc_stat[PC_ST_BUGS]++;
			return PC_E_INTERNAL;
		} else {
			record[i] = (uint32_t)ovector[i];
			record[i + 1] = (uint32_t)ovector[i + 1];
		}
	}
	d->count++;
	return d->count == d->max ? SINK_FULL_AFTER : SINK_NEXT;
}

/* Finds the matches of a code from args->start into args->records */
/*** Callouts (Phase 2 SPEC 4.5) ***/

typedef struct {
	pc_callout_fn fn;
	void *ctx;
	int wide;
	PCRE2_SPTR subject;
	size_t length;
} calloutTramp;

/* PCRE2's callout, as the engine's pc_callout */
static int
calloutTrampoline(pcre2_callout_block *cb, void *data)
{
	calloutTramp *t = data;
	pc_callout c;

	c.number = cb->callout_number;
	c.string = cb->callout_string;
	c.stringLength = cb->callout_string != NULL ? cb->callout_string_length : 0;
	c.stringOffset = cb->callout_string_offset;
	c.position = cb->current_position;
	c.startMatch = cb->start_match;
	c.captureTop = cb->capture_top;
	c.captureLast = cb->capture_last;
	c.ovector = (const size_t *)cb->offset_vector;
	c.mark = cb->mark;
	c.markLength = cb->mark != NULL ? (size_t)cb->mark[-1] : 0;	/* (its length precedes the name) */
	c.patternPosition = cb->pattern_position;
	c.nextItemLength = cb->next_item_length;
	c.flags = cb->callout_flags;
	c.wide = t->wide;
	c.subject = t->subject;
	c.subjectLength = t->length;
	return t->fn(t->ctx, &c);
}

static void freeCalloutContexts(iter *it);

/* The match context (the scan's limits and the callout), match data and
   JIT stack of a scan with callouts: 0, or PCRE2_ERROR_NOMEMORY */
static int
calloutContexts(pc_slot *slot, const pc_limits *limits, const pc_scan_args *args, iter *it, calloutTramp *tramp)
{
	tramp->fn = args->callout;
	tramp->ctx = args->calloutCtx;
	tramp->wide = PC_W == 32;
	tramp->subject = (PCRE2_SPTR)args->subject;
	tramp->length = args->length;
	it->callouts = 1;
	it->mctx = pcre2_match_context_create(gctx);
	it->md = pcre2_match_data_create(slot->pairs, gctx);
	if ((slot->flags & PC_S_JIT) && !args->noJit) {
		it->ownStack = pcre2_jit_stack_create(PC_JIT_STACK_START, (size_t)limits->jitStackMaxKiB << 10, gctx);
	}
	if (it->mctx == NULL || it->md == NULL || ((slot->flags & PC_S_JIT) && !args->noJit && it->ownStack == NULL)) {
		freeCalloutContexts(it);
		return PCRE2_ERROR_NOMEMORY;
	}
	/* R4: the one call of pcre2_set_callout, on this scan's own context */
	pcre2_set_callout(it->mctx, calloutTrampoline, tramp);    /* R4: */
	return 0;
}

static void
freeCalloutContexts(iter *it)
{
	pcre2_jit_stack_free(it->ownStack);
	pcre2_match_data_free(it->md);
	pcre2_match_context_free(it->mctx);
	it->ownStack = NULL;
	it->md = NULL;
	it->mctx = NULL;
}

/* pcre2_callout_enumerate into 5 words per callout */
typedef struct {
	uint32_t *out;
	size_t cap, count;
} enumData;

static int
enumerateOne(pcre2_callout_enumerate_block *b, void *data)
{
	enumData *d = data;

	if (d->count < d->cap) {
		uint32_t *e = d->out + 5 * d->count;

		e[0] = b->callout_number;
		e[1] = b->callout_string != NULL ? (uint32_t)b->callout_string_offset : PC_UNSET32;
		e[2] = b->callout_string != NULL ? (uint32_t)b->callout_string_length : 0;
		e[3] = (uint32_t)b->pattern_position;
		e[4] = (uint32_t)b->next_item_length;
	}
	d->count++;
	return 0;
}

PC_API int
PC_WFN(callout_enumerate)(void *code, uint32_t *out, size_t cap, size_t *count)
{
	enumData d;
	int rc;

	d.out = out;
	d.cap = cap;
	d.count = 0;
	rc = pcre2_callout_enumerate((pcre2_code *)code, enumerateOne, &d);
	*count = d.count;
	return rc;
}

PC_API int
PC_WFN(scan)(pc_slot *slot, const pc_scan_args *args, const pc_limits *limits, pc_scan_out *out)
{
	static const PCRE2_UCHAR empty[1] = { 0 };
	scanSinkData data;
	calloutTramp tramp;
	iter it;
	int status;

	out->count = 0;
	out->next = args->start;
	out->nextOptions = 0;
	out->errorOffset = 0;
	out->window = args->window == 0 ? 1 : args->window;
	out->retries = 0;
	if (PC_WFN(init)() != 0) {
		return PCRE2_ERROR_NOMEMORY;
	}
	memset(&it, 0, sizeof it);
	if (args->callout != NULL) {
		/* a scan with callouts: a match context, match data and JIT stack of
		   its own, which a scan run by one of its callouts cannot touch */
		if ((status = calloutContexts(slot, limits, args, &it, &tramp)) != 0) {
			return status;
		}
	} else {
		if (ensureMatchData(slot->pairs, &out->flags) != 0) {
			return PCRE2_ERROR_NOMEMORY;
		}
		it.mctx = mctx;
		it.md = md;
	}
	it.slot = slot;
	it.limits = limits;
	it.subject = args->length != 0 ? (PCRE2_SPTR)args->subject : empty;
	it.length = args->length;
	it.pos = args->start;
	it.base = args->options & ~(uint32_t)PCRE2_NOTEMPTY_ATSTART;
	it.again = args->options & PCRE2_NOTEMPTY_ATSTART;
	it.utfCheck = args->validated ? PCRE2_NO_UTF_CHECK : 0;
	it.noJit = args->noJit || (args->options & PCRE2_NO_JIT) ? PCRE2_NO_JIT : 0;
	it.window = args->window;
	it.sink = scanSink;
	it.data = &data;
	data.records = args->records;
	data.max = args->max;
	data.count = 0;
	status = iterate(&it);
	out->count = data.count;
	out->next = it.pos;
	out->nextOptions = it.again;
	out->flags |= it.flags;
	out->errorOffset = it.errorOffset;
	out->window = it.window;
	out->retries = it.retries;
	if (args->callout != NULL) {
		freeCalloutContexts(&it);
	} else {
		afterCall();
	}
	return status;
}

/*** Substitution (SPEC 3.9.5) ***/

typedef struct {
	const pc_subst_args *args;
	pc_subst_state *st;
	PCRE2_SPTR replacement;
	PCRE2_UCHAR *scratch;   /* the expansion of one match (tracked) */
	size_t scratchUnits;
	int replacementChecked; /* the UTF modes: PCRE2 checked the replacement in this call */
} substSinkData;

#define SCRATCH_START 256

/* The offset of the first invalid character of a UTF replacement (the
   offset PCRE2's message refers to); the length when it is valid */
static size_t
invalidUtfOffset(PCRE2_SPTR s, size_t n)
{
	size_t i = 0;

#if PC_W == 32
	for (i = 0; i < n; i++) {
		if (s[i] > 0x10FFFF || (s[i] >= 0xD800 && s[i] <= 0xDFFF)) {
			return i;
		}
	}
#else
	while (i < n) {
		uint32_t c = s[i], min, cp, k, more;

		if (c < 0x80) {
			i++;
			continue;
		}
		if (c >= 0xC2 && c <= 0xDF) {
			more = 1, min = 0x80, cp = c & 0x1F;
		} else if (c >= 0xE0 && c <= 0xEF) {
			more = 2, min = 0x800, cp = c & 0x0F;
		} else if (c >= 0xF0 && c <= 0xF4) {
			more = 3, min = 0x10000, cp = c & 0x07;
		} else {
			return i;
		}
		if (n - i <= more) {
			return i;
		}
		for (k = 1; k <= more; k++) {
			if ((s[i + k] & 0xC0) != 0x80) {
				return i;
			}
			cp = (cp << 6) | (s[i + k] & 0x3F);
		}
		if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
			return i;
		}
		i += 1 + more;
	}
#endif
	return n;
}

/* substitution: the gap before the match and the match's expansion into
   dest, or SINK_STOP_HERE when dest has no room for them */
static int
substSink(iter *it, int rc)
{
	substSinkData *d = it->data;
	pc_subst_state *st = d->st;
	const pc_subst_args *args = d->args;
	PCRE2_SIZE *ovector = pcre2_get_ovector_pointer(md);
	size_t s = ovector[0], e = ovector[1], gap, outlen;
	uint32_t word = it->word | d->args->sflags | PCRE2_SUBSTITUTE_MATCHED | PCRE2_SUBSTITUTE_REPLACEMENT_ONLY
	              | PCRE2_SUBSTITUTE_OVERFLOW_LENGTH;
	PCRE2_UCHAR *out = (PCRE2_UCHAR *)args->dest;
	int src;

	(void)rc;
	if (!(st->copiedUpTo <= s && s <= e && e <= it->length)) {
		pc_stat[PC_ST_BUGS]++;
		return PC_E_INTERNAL;
	}
	if (!d->replacementChecked) {
		/* PCRE2 checks a UTF replacement unless NO_UTF_CHECK: once per call */
		word &= ~(uint32_t)PCRE2_NO_UTF_CHECK;
	}
	for (;;) {
		outlen = d->scratchUnits;
		/* the exact pcre2_match that produced md: same code, subject,
		   length, start offset and option word (SUBSTITUTE_MATCHED) */
		src = pcre2_substitute((pcre2_code *)it->slot->code, it->subject, it->length, it->pos, word, md, mctx,
		                       d->replacement, args->replacementLength, d->scratch, &outlen);
		if (src == PCRE2_ERROR_NOMEMORY && outlen != PCRE2_UNSET && outlen > d->scratchUnits) {
			PCRE2_UCHAR *bigger;

			if (outlen > SIZE_MAX / sizeof(PCRE2_UCHAR)
			    || (bigger = pc_track_malloc(outlen * sizeof(PCRE2_UCHAR), NULL)) == NULL) {
				it->flags |= PC_H_BUDGET;
				return PCRE2_ERROR_NOMEMORY;
			}
			pc_track_free(d->scratch, NULL);
			d->scratch = bigger;
			d->scratchUnits = outlen;
			continue;
		}
		break;
	}
	if (src < 0) {
		if (src == PCRE2_ERROR_BADOFFSETLIMIT
		    || (src <= PCRE2_ERROR_DIFFSUBSPATTERN && src >= PCRE2_ERROR_DIFFSUBSOPTIONS)) {
			pc_stat[PC_ST_BUGS]++;	/* the MATCHED preconditions: a plugin bug */
		}
		if (isUtfError(src)) {
			st->replError = invalidUtfOffset(d->replacement, args->replacementLength);
		} else if (outlen != PCRE2_UNSET) {
			st->replError = outlen;	/* a syntax error in the replacement */
		}
		if (src == PCRE2_ERROR_NOMEMORY && pc_tracker.refused) {
			it->flags |= PC_H_BUDGET;
		}
		return src;
	}
	d->replacementChecked = 1;
	gap = s - st->copiedUpTo;
	if (args->destUnits - st->written < gap || args->destUnits - st->written - gap < outlen) {
		st->needed = gap + outlen;
		return SINK_STOP_HERE;
	}
	if (gap != 0) {
		memcpy(out + st->written, it->subject + st->copiedUpTo, gap * sizeof(PCRE2_UCHAR));
	}
	if (outlen != 0) {
		memcpy(out + st->written + gap, d->scratch, outlen * sizeof(PCRE2_UCHAR));
	}
	st->written += gap + outlen;
	st->copiedUpTo = e;
	st->count++;
	return args->global ? SINK_NEXT : SINK_DONE_AFTER;
}

/* Substitutes the matches from st->next (phase 0), then copies the tail
 * (phase 1): PC_END (dest[0, written) is the result), PC_FULL (OVERFLOW:
 * dest needs st->needed units from st->written; the pending match or the
 * tail is done again by the next call), PC_INCOMPLETE, a negative PCRE2
 * code, or PC_E_INTERNAL. */
PC_API int
PC_WFN(substitute)(pc_slot *slot, const pc_subst_args *args, const pc_limits *limits, pc_subst_state *st)
{
	static const PCRE2_UCHAR empty[1] = { 0 };
	PCRE2_SPTR subject = args->length != 0 ? (PCRE2_SPTR)args->subject : empty;
	PCRE2_UCHAR *out = (PCRE2_UCHAR *)args->dest;
	int status = PC_END;

	st->needed = 0;
	st->replError = 0;
	if (st->phase == 0 && !args->global && st->count != 0) {
		st->phase = 1;		/* the first substitution is done */
	}
	if (st->phase == 0) {
		substSinkData data;
		iter it;

		if (PC_WFN(init)() != 0) {
			return PCRE2_ERROR_NOMEMORY;
		}
		if (ensureMatchData(slot->pairs, &st->flags) != 0) {
			return PCRE2_ERROR_NOMEMORY;
		}
		memset(&data, 0, sizeof data);
		data.args = args;
		data.st = st;
		data.replacement = args->replacementLength != 0 ? (PCRE2_SPTR)args->replacement : empty;
		if ((data.scratch = pc_track_malloc(SCRATCH_START * sizeof(PCRE2_UCHAR), NULL)) == NULL) {
			st->flags |= PC_H_BUDGET;
			return PCRE2_ERROR_NOMEMORY;
		}
		data.scratchUnits = SCRATCH_START;
		memset(&it, 0, sizeof it);
		it.mctx = mctx;
		it.md = md;
		it.slot = slot;
		it.limits = limits;
		it.subject = subject;
		it.length = args->length;
		it.pos = st->next;
		it.base = args->options & ~(uint32_t)PCRE2_NOTEMPTY_ATSTART;
		it.again = st->nextOptions;
		it.utfCheck = args->validated ? PCRE2_NO_UTF_CHECK : 0;
		it.noJit = args->noJit || (args->options & PCRE2_NO_JIT) ? PCRE2_NO_JIT : 0;
		it.window = st->window;
		it.sink = substSink;
		it.data = &data;
		status = iterate(&it);
		pc_track_free(data.scratch, NULL);
		st->next = it.pos;
		st->nextOptions = it.again;
		st->window = it.window;
		st->flags |= it.flags;
		st->retries = it.retries;
		afterCall();
		if (status != PC_END) {
			return status;	/* OVERFLOW (PC_FULL), INCOMPLETE or an error */
		}
		st->phase = 1;
	}
	/* the tail after the last substitution */
	{
		size_t tail = args->length - st->copiedUpTo;

		if (st->copiedUpTo > args->length || st->written > args->destUnits) {
			pc_stat[PC_ST_BUGS]++;
			return PC_E_INTERNAL;
		}
		if (args->destUnits - st->written < tail) {
			st->needed = tail;
			return PC_FULL;
		}
		if (tail != 0) {
			memcpy(out + st->written, subject + st->copiedUpTo, tail * sizeof(PCRE2_UCHAR));
		}
		st->written += tail;
		st->copiedUpTo = args->length;
		st->next = args->length;
		st->nextOptions = 0;
	}
	return status;
}

/* PCRE2's raw name table (SPEC 3.9.6): name count x entry size code units */
PC_API int
PC_WFN(name_table)(void *code, uint8_t *dst, size_t cap, size_t *written)
{
	uint32_t count = info32((pcre2_code *)code, PCRE2_INFO_NAMECOUNT);
	uint32_t entry = info32((pcre2_code *)code, PCRE2_INFO_NAMEENTRYSIZE);
	size_t bytes = (size_t)count * entry * sizeof(PCRE2_UCHAR);
	PCRE2_SPTR table = NULL;

	*written = bytes;
	if (bytes > cap) {
		return PC_E_BUFFER;
	}
	if (bytes != 0) {
		if (pcre2_pattern_info((pcre2_code *)code, PCRE2_INFO_NAMETABLE, (void *)&table) != 0 || table == NULL) {
			*written = 0;
			return PC_E_INTERNAL;
		}
		memcpy(dst, table, bytes);
	}
	return 0;
}
