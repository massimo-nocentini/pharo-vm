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

/*** Scanning (SPEC 3.6 without windows, section 10) ***/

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

/* Finds the matches of a code from args->start, one pcre2_match per match:
 * every match passes the image's own options (NOTBOL, NOTEOL, NOTEMPTY,
 * NO_JIT, ANCHORED, ENDANCHORED), only NOTEMPTY_ATSTART changes, as
 * pcre2_next_match sets it.  A JIT_STACKLIMIT is retried once with the
 * width's JIT stack (the code is flagged PC_S_BIGSTACK for good), then with
 * the interpreter for the rest of the call.  In the UTF modes the first
 * pcre2_match checks the subject (from start - max lookbehind to the end),
 * later ones of the same call pass NO_UTF_CHECK.  The match data is used
 * only after a pcre2_match of this call (rule R11): its subject pointer is
 * stale between calls.
 * Answers PC_END, PC_FULL, PC_INCOMPLETE, a negative PCRE2 code, or
 * PC_E_INTERNAL (an ovector outside the subject: a plugin bug). */
PC_API int
PC_WFN(scan)(pc_slot *slot, const pc_scan_args *args, const pc_limits *limits, pc_scan_out *out)
{
	static const PCRE2_UCHAR empty[1] = { 0 };
	pcre2_code *code = (pcre2_code *)slot->code;
	PCRE2_SPTR subject = args->length != 0 ? (PCRE2_SPTR)args->subject : empty;
	size_t length = args->length, pos = args->start;
	uint32_t base = args->options & ~(uint32_t)PCRE2_NOTEMPTY_ATSTART;
	uint32_t again = args->options & PCRE2_NOTEMPTY_ATSTART;
	uint32_t utfCheck = args->validated ? PCRE2_NO_UTF_CHECK : 0;
	uint32_t noJit = args->noJit || (base & PCRE2_NO_JIT) ? PCRE2_NO_JIT : 0;
	uint32_t pairs = slot->pairs, k = 0, i;
	int utf = (slot->flags & PC_S_UTF) != 0, status;

	out->count = 0;
	out->next = pos;
	out->nextOptions = 0;
	out->errorOffset = 0;
	if (PC_WFN(init)() != 0) {
		return PCRE2_ERROR_NOMEMORY;
	}
	if (md == NULL || mdPairs < pairs) {
		pcre2_match_data_free(md);
		mdPairs = 0;
		if ((md = pcre2_match_data_create(pairs, gctx)) == NULL) {
			out->flags |= pc_tracker.refused ? PC_H_BUDGET : 0;
			return PCRE2_ERROR_NOMEMORY;
		}
		mdPairs = pairs;
	}
	pcre2_set_offset_limit(mctx, PCRE2_UNSET);
	pcre2_set_match_limit(mctx, limits->matchLimit);
	pcre2_set_depth_limit(mctx, limits->depthLimit);
	pcre2_set_heap_limit(mctx, limits->heapLimitKiB);
	if ((slot->flags & PC_S_BIGSTACK) && ensureJitStack(limits->jitStackMaxKiB)) {
		pcre2_jit_stack_assign(mctx, NULL, jitStack);
	} else {
		pcre2_jit_stack_assign(mctx, NULL, NULL);	/* PCRE2's 32 KiB machine stack */
	}
	for (;;) {
		PCRE2_SIZE *ovector;
		int rc;

		/* match-time ANCHORED or ENDANCHORED make pcre2_match interpret */
		if ((slot->flags & PC_S_JIT) && !noJit && !(base & (PCRE2_ANCHORED | PCRE2_ENDANCHORED))) {
			out->flags |= PC_H_JIT;
		}
		rc = pcre2_match(code, subject, length, pos, base | again | utfCheck | noJit, md, mctx);
		if (rc == PCRE2_ERROR_JIT_STACKLIMIT && !(slot->flags & PC_S_BIGSTACK)
		    && ensureJitStack(limits->jitStackMaxKiB)) {
			slot->flags |= PC_S_BIGSTACK;
			pcre2_jit_stack_assign(mctx, NULL, jitStack);
			out->flags |= PC_H_JITSTACK;
			pc_stat[PC_ST_JIT_STACK_RETRIES]++;
			rc = pcre2_match(code, subject, length, pos, base | again | utfCheck | noJit, md, mctx);
		}
		if (rc == PCRE2_ERROR_JIT_STACKLIMIT) {
			noJit = PCRE2_NO_JIT;	/* the interpreter, for the rest of the call */
			out->flags |= PC_H_FALLBACK;
			pc_stat[PC_ST_FALLBACKS]++;
			rc = pcre2_match(code, subject, length, pos, base | again | utfCheck | noJit, md, mctx);
		}
		if (utf && !isUtfError(rc) && rc != PCRE2_ERROR_BADUTFOFFSET) {
			utfCheck = PCRE2_NO_UTF_CHECK;	/* this call's subject is valid from start - lookbehind */
		}
		if (rc == PCRE2_ERROR_NOMATCH) {
			status = PC_END;
			break;
		}
		if (rc < 0) {
			if (isUtfError(rc)) {
				out->errorOffset = pcre2_get_startchar(md);
			}
			if (rc == PCRE2_ERROR_NOMEMORY && pc_tracker.refused) {
				out->flags |= PC_H_BUDGET;
			}
			status = rc;
			break;
		}
		ovector = pcre2_get_ovector_pointer(md);
		for (i = 0; i < 2 * pairs; i += 2) {
			uint32_t *record = args->records + (size_t)k * pairs * 2 + i;

			if (i >= 2 * (uint32_t)rc || ovector[i] == PCRE2_UNSET) {
				record[0] = record[1] = PC_UNSET32;
			} else if (ovector[i] > ovector[i + 1] || ovector[i + 1] > length) {
				pc_stat[PC_ST_BUGS]++;
				status = PC_E_INTERNAL;
				goto done;
			} else {
				record[0] = (uint32_t)ovector[i];
				record[1] = (uint32_t)ovector[i + 1];
			}
		}
		k++;
		if (!pcre2_next_match(md, &pos, &again)) {
			status = PC_END;
			break;
		}
		if (k == args->max) {
			status = PC_FULL;
			break;
		}
		if (limits->deadline != 0 && pc_now_us() >= limits->deadline) {
			status = PC_INCOMPLETE;
			break;
		}
	}
done:
	out->count = k;
	out->next = pos;
	out->nextOptions = again;
	/* frames hygiene: the heap frames of a big match are not kept */
	if (pcre2_get_match_data_heapframes_size(md) > PC_FRAMES_KEEP) {
		PC_WFN(release_caches)();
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
