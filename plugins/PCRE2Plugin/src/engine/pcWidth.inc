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
PC_WFN(shutdown)(void)
{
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
