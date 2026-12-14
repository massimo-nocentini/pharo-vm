/* TreeSitterPlugin.c -- VM glue for TreeSitterPlugin (protocol 1).
 *
 * This is the ONLY file of TreeSitterPlugin that includes VM headers, and it
 * NEVER includes tree_sitter/api.h.  All parsing, incremental editing, tape
 * extraction, query compilation, and predicate evaluation live in the pure C11
 * engine (src/engine/ts*.c) exposed through tsEngine.h.
 *
 * Allocation & GC: every Spur allocation uses instantiateClassindexableSize,
 * which never triggers a GC (Spur schedules a scavenge and allocates in old
 * space if eden is full), performed only AFTER all C reads and engine calls
 * complete.  Every pointer store goes through storePointerofObjectwithValue
 * into freshly allocated Arrays.  Any 0 allocation cleans up newly created C
 * handles/buffers and fails with PrimErrNoMemory.
 *
 * Every primitive has accessor depth 0.  On Emscripten (SQUEAK_BUILTIN_PLUGIN),
 * TreeSitterPlugin_exports follows cmake/emscripten/genPrimitiveTable.cmake's
 * exact line format.
 */

#include <stdint.h>
#include <string.h>
#include <time.h>

#include "sqConfig.h"
#include "virtualMachine.h"
#include "sqPlatformSpecific.h"

#include "tsEngine.h"

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

typedef char ts_sqInt_must_have_64_bits[sizeof(sqInt) == 8 ? 1 : -1];

#ifndef PHARO_TREESITTER_VERSION
# define PHARO_TREESITTER_VERSION "0.27.3"
#endif

#define TS_PLUGIN_VERSION "TreeSitterPlugin 1.0 (tree-sitter " PHARO_TREESITTER_VERSION ")"
#ifdef __EMSCRIPTEN__
# define TS_PLATFORM "emscripten"
#else
# define TS_PLATFORM "native"
#endif

static struct VirtualMachine *interpreterProxy;
static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"TreeSitterPlugin (i)";
#else
	"TreeSitterPlugin (e)";
#endif

EXPORT(const char*) getModuleName(void);
EXPORT(sqInt) initialiseModule(void);
EXPORT(sqInt) shutdownModule(void);
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter);

EXPORT(sqInt) primitiveInfo(void);
EXPORT(sqInt) primitiveStatistics(void);
EXPORT(sqInt) primitiveSetBudgets(void);
EXPORT(sqInt) primitiveLanguageInfo(void);
EXPORT(sqInt) primitiveParseOneShot(void);
EXPORT(sqInt) primitiveParserNew(void);
EXPORT(sqInt) primitiveParserFree(void);
EXPORT(sqInt) primitiveParserParse(void);
EXPORT(sqInt) primitiveTreeEdit(void);
EXPORT(sqInt) primitiveTreeChangedRanges(void);
EXPORT(sqInt) primitiveTreeTape(void);
EXPORT(sqInt) primitiveTreeSExp(void);
EXPORT(sqInt) primitiveTreeNodeAt(void);
EXPORT(sqInt) primitiveTreeFree(void);
EXPORT(sqInt) primitiveQueryCompile(void);
EXPORT(sqInt) primitiveQueryExec(void);
EXPORT(sqInt) primitiveQueryFree(void);
EXPORT(sqInt) primitiveFreeAll(void);

/*** Module lifecycle ***/

static uint64_t
loadSeed(void)
{
	uint64_t z = (uint64_t)time(NULL) * 0x9E3779B97F4A7C15ULL;
	int local = 0;

	z ^= (uint64_t)clock() << 17;
	z ^= (uint64_t)interpreterProxy->getThisSessionID() * 0xD6E8FEB86659FD93ULL;
	z ^= (uint64_t)(uintptr_t)&interpreterProxy;
	z ^= (uint64_t)(uintptr_t)&local << 11;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
	return z ^ (z >> 31);
}

EXPORT(const char*)
getModuleName(void)
{
	return moduleName;
}

EXPORT(sqInt)
initialiseModule(void)
{
	ts_engine_init(loadSeed());
	return 1;
}

EXPORT(sqInt)
shutdownModule(void)
{
	ts_engine_shutdown();
	return 1;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
	    && interpreterProxy->minorVersion() >= VM_PROXY_MINOR;
}

/*** Helpers ***/

#ifndef PrimErrLimitExceeded
# define PrimErrLimitExceeded 15
#endif
#ifndef PrimErrNoCMemory
# define PrimErrNoCMemory 10
#endif

static sqInt
failEngineError(int rc)
{
	switch (rc) {
	case TS_E_NOT_FOUND: return interpreterProxy->primitiveFailFor(PrimErrNotFound);
	case TS_E_NO_MEM:    return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	case TS_E_LIMIT:     return interpreterProxy->primitiveFailFor(PrimErrLimitExceeded);
	case TS_E_BAD_EDIT:
	case TS_E_MISMATCH:
	case TS_E_BAD_ARG:
	default:             return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
}

static int
readSmallIntAt(int offset, sqInt *out_val)
{
	sqInt oop = interpreterProxy->stackValue(offset);
	if (!interpreterProxy->isIntegerObject(oop)) {
		return 0;
	}
	*out_val = interpreterProxy->integerValueOf(oop);
	return 1;
}

static int
readU32At(int offset, uint32_t *out_val)
{
	sqInt v;
	if (!readSmallIntAt(offset, &v) || v < 0 || (uint64_t)v > 0xFFFFFFFFULL) {
		return 0;
	}
	*out_val = (uint32_t)v;
	return 1;
}

static int
readU64At(int offset, uint64_t *out_val)
{
	sqInt v;
	if (!readSmallIntAt(offset, &v) || v < 0) {
		return 0;
	}
	*out_val = (uint64_t)v;
	return 1;
}

/* Accepts ByteString, ByteSymbol, or ByteArray (any bytes-format object). */
static int
readBytesAt(int offset, const uint8_t **out_ptr, size_t *out_len)
{
	sqInt oop = interpreterProxy->stackValue(offset);
	if (!interpreterProxy->isBytes(oop)) {
		return 0;
	}
	*out_len = (size_t)interpreterProxy->byteSizeOf(oop);
	*out_ptr = (const uint8_t *)interpreterProxy->firstIndexableField(oop);
	return (*out_len == 0) || (*out_ptr != NULL);
}

static sqInt
allocString(const char *s, size_t len)
{
	sqInt oop = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classString(), (sqInt)len);
	if (!oop) return 0;
	if (len > 0 && s != NULL) {
		memcpy(interpreterProxy->firstIndexableField(oop), s, len);
	}
	return oop;
}

static sqInt
allocCString(const char *s)
{
	return allocString(s, s ? strlen(s) : 0u);
}

static sqInt
allocByteArray(const void *data, size_t len)
{
	sqInt oop = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classByteArray(), (sqInt)len);
	if (!oop) return 0;
	if (len > 0 && data != NULL) {
		memcpy(interpreterProxy->firstIndexableField(oop), data, len);
	}
	return oop;
}

static sqInt
allocBitmap(const uint32_t *words, size_t word_count)
{
	sqInt oop = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classBitmap(), (sqInt)word_count);
	if (!oop) return 0;
	if (word_count > 0 && words != NULL) {
		memcpy(interpreterProxy->firstIndexableField(oop), words, word_count * sizeof(uint32_t));
	}
	return oop;
}

static sqInt
allocArray(sqInt size)
{
	return interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), size);
}

static void
putObj(sqInt arr, sqInt idx, sqInt val)
{
	interpreterProxy->storePointerofObjectwithValue(idx, arr, val);
}

static void
putInt(sqInt arr, sqInt idx, uint64_t val)
{
	/* Clamp to 60-bit signed positive SmallInteger max just in case */
	if (val > 0x0FFFFFFFFFFFFFFFULL) {
		val = 0x0FFFFFFFFFFFFFFFULL;
	}
	interpreterProxy->storePointerofObjectwithValue(idx, arr, interpreterProxy->integerObjectOf((sqInt)val));
}

static void
putBool(sqInt arr, sqInt idx, int flag)
{
	interpreterProxy->storePointerofObjectwithValue(idx, arr,
		flag ? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}

/*** Primitives ***/

/* primitiveInfo -> Array(7):
 *   1: protocolVersion (1)
 *   2: pluginVersion (ByteString)
 *   3: tsAbiVersion (SmallInteger)
 *   4: tsMinAbiVersion (SmallInteger)
 *   5: platform ('native' | 'emscripten')
 *   6: languageNames (Array of ByteStrings)
 *   7: defaultLimits (Array: memBudget, timeoutMicros, maxSteps, maxInputBytes, maxQueryBytes, maxNodes, maxDepth) */
EXPORT(sqInt)
primitiveInfo(void)
{
	sqInt ans, ver, plat, langs, limits;
	uint32_t nlangs, i;

	if (interpreterProxy->methodArgumentCount() != 0) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	nlangs = ts_engine_language_count();
	ans = allocArray(7);
	ver = allocCString(TS_PLUGIN_VERSION);
	plat = allocCString(TS_PLATFORM);
	langs = allocArray((sqInt)nlangs);
	limits = allocArray(7);
	if (!ans || !ver || !plat || !langs || !limits) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	for (i = 0; i < nlangs; i++) {
		sqInt s = allocCString(ts_engine_language_name(i));
		if (!s) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
		putObj(langs, (sqInt)i, s);
	}
	putInt(limits, 0, TS_DEFAULT_MEM_BUDGET_BYTES);
	putInt(limits, 1, TS_DEFAULT_TIMEOUT_MICROS);
	putInt(limits, 2, TS_DEFAULT_MAX_STEPS);
	putInt(limits, 3, TS_DEFAULT_MAX_INPUT_BYTES);
	putInt(limits, 4, TS_DEFAULT_MAX_QUERY_BYTES);
	putInt(limits, 5, TS_DEFAULT_MAX_NODES);
	putInt(limits, 6, TS_DEFAULT_MAX_DEPTH);

	putInt(ans, 0, TS_PROTOCOL_VERSION);
	putObj(ans, 1, ver);
	putInt(ans, 2, ts_engine_abi_version());
	putInt(ans, 3, ts_engine_min_abi_version());
	putObj(ans, 4, plat);
	putObj(ans, 5, langs);
	putObj(ans, 6, limits);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveStatistics -> Array(11) */
EXPORT(sqInt)
primitiveStatistics(void)
{
	ts_stats st;
	sqInt ans;

	if (interpreterProxy->methodArgumentCount() != 0) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	ts_engine_get_stats(&st);
	ans = allocArray(11);
	if (!ans) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);

	putInt(ans, 0, st.live_bytes);
	putInt(ans, 1, st.peak_bytes);
	putInt(ans, 2, st.alloc_count);
	putInt(ans, 3, st.free_count);
	putInt(ans, 4, st.live_parsers);
	putInt(ans, 5, st.live_trees);
	putInt(ans, 6, st.live_queries);
	putInt(ans, 7, st.oom_trips);
	putInt(ans, 8, st.mem_budget);
	putInt(ans, 9, st.timeout_micros);
	putInt(ans, 10, st.max_steps);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveSetBudgets: memBudget timeoutMicros: timeoutMicros maxSteps: maxSteps -> true */
EXPORT(sqInt)
primitiveSetBudgets(void)
{
	uint64_t mem_budget, timeout_us, max_steps;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(2, &mem_budget) || !readU64At(1, &timeout_us) || !readU64At(0, &max_steps)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_set_budgets(mem_budget, timeout_us, max_steps);
	if (rc != 0) return failEngineError(rc);
	return interpreterProxy->methodReturnValue(interpreterProxy->trueObject());
}

/* primitiveLanguageInfo: langName -> Array(8):
 *   1: name (ByteString)
 *   2: abiVersion (SmallInteger)
 *   3: symbolCount (SmallInteger)
 *   4: fieldCount (SmallInteger)
 *   5: symbolNamesNul (ByteArray, NUL-separated UTF-8)
 *   6: symbolTypes (ByteArray, 1 byte per symbol: TSSymbolType)
 *   7: fieldNamesNul (ByteArray, NUL-separated UTF-8 starting at fieldId 0="")
 *   8: highlightsQuery (ByteArray, upstream queries/highlights.scm) */
EXPORT(sqInt)
primitiveLanguageInfo(void)
{
	const uint8_t *name_ptr;
	size_t name_len;
	ts_lang_info info;
	char *sym_names = NULL;
	size_t sym_names_len = 0;
	uint8_t *sym_flags = NULL;
	size_t sym_flags_len = 0;
	char *field_names = NULL;
	size_t field_names_len = 0;
	sqInt ans, sname, bsym, bflg, bfld, bhl;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readBytesAt(0, &name_ptr, &name_len)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_language_info((const char *)name_ptr, name_len, &info,
		&sym_names, &sym_names_len,
		&sym_flags, &sym_flags_len,
		&field_names, &field_names_len);
	if (rc != 0) return failEngineError(rc);

	ans = allocArray(8);
	sname = allocCString(info.name);
	bsym = allocByteArray(sym_names, sym_names_len);
	bflg = allocByteArray(sym_flags, sym_flags_len);
	bfld = allocByteArray(field_names, field_names_len);
	bhl = allocByteArray(info.highlights_query, info.highlights_query_len);

	ts_engine_free_buf(sym_names);
	ts_engine_free_buf(sym_flags);
	ts_engine_free_buf(field_names);

	if (!ans || !sname || !bsym || !bflg || !bfld || !bhl) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	putObj(ans, 0, sname);
	putInt(ans, 1, info.abi_version);
	putInt(ans, 2, info.symbol_count);
	putInt(ans, 3, info.field_count);
	putObj(ans, 4, bsym);
	putObj(ans, 5, bflg);
	putObj(ans, 6, bfld);
	putObj(ans, 7, bhl);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveParseOneShot: langName source: bytes flags: flags maxNodes: maxNodes maxDepth: maxDepth
 *   -> Array(4): { status, nodeCount, hasError, tapeBitmapOrNil } */
EXPORT(sqInt)
primitiveParseOneShot(void)
{
	const uint8_t *lang_ptr, *src_ptr;
	size_t lang_len, src_len;
	uint32_t flags, max_nodes, max_depth;
	ts_tape_result res;
	sqInt ans, tape;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 5) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readBytesAt(4, &lang_ptr, &lang_len) ||
	    !readBytesAt(3, &src_ptr, &src_len) ||
	    !readU32At(2, &flags) ||
	    !readU32At(1, &max_nodes) ||
	    !readU32At(0, &max_depth)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_parse_oneshot((const char *)lang_ptr, lang_len,
		src_ptr, src_len, flags, max_nodes, max_depth, &res);
	if (rc != 0) return failEngineError(rc);

	ans = allocArray(4);
	if (res.status == TS_STATUS_OK) {
		tape = allocBitmap(res.words, res.word_count);
	} else {
		tape = interpreterProxy->nilObject();
	}
	ts_engine_free_buf(res.words);

	if (!ans || !tape) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	putInt(ans, 0, (uint64_t)res.status);
	putInt(ans, 1, res.node_count);
	putBool(ans, 2, res.has_error);
	putObj(ans, 3, tape);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveParserNew: langName -> parserHandle */
EXPORT(sqInt)
primitiveParserNew(void)
{
	const uint8_t *lang_ptr;
	size_t lang_len;
	uint64_t handle = 0;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readBytesAt(0, &lang_ptr, &lang_len)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_parser_new((const char *)lang_ptr, lang_len, &handle);
	if (rc != 0) return failEngineError(rc);
	return interpreterProxy->methodReturnValue(interpreterProxy->integerObjectOf((sqInt)handle));
}

/* primitiveParserFree: parserHandle -> true */
EXPORT(sqInt)
primitiveParserFree(void)
{
	uint64_t handle;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(0, &handle)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_parser_free(handle);
	if (rc != 0) return failEngineError(rc);
	return interpreterProxy->methodReturnValue(interpreterProxy->trueObject());
}

/* primitiveParserParse: parserHandle oldTree: oldTreeHandleOrZero source: bytes
 *   -> Array(4): { status, treeHandleOrZero, hasError, rootDescendantCount } */
EXPORT(sqInt)
primitiveParserParse(void)
{
	uint64_t parser_handle, old_tree_handle;
	const uint8_t *src_ptr;
	size_t src_len;
	ts_parse_result res;
	sqInt ans;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(2, &parser_handle) ||
	    !readU64At(1, &old_tree_handle) ||
	    !readBytesAt(0, &src_ptr, &src_len)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_parser_parse(parser_handle, old_tree_handle, src_ptr, src_len, &res);
	if (rc != 0) return failEngineError(rc);

	ans = allocArray(4);
	if (!ans) {
		if (res.status == TS_STATUS_OK && res.tree_handle != 0) {
			(void)ts_engine_tree_free(res.tree_handle);
		}
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	putInt(ans, 0, (uint64_t)res.status);
	putInt(ans, 1, res.tree_handle);
	putBool(ans, 2, res.has_error);
	putInt(ans, 3, res.root_descendant_count);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveTreeEdit: treeHandle editWords: wordArrayOrBitmapOf9 -> true */
EXPORT(sqInt)
primitiveTreeEdit(void)
{
	uint64_t tree_handle;
	sqInt words_oop;
	const uint32_t *w;
	ts_edit_spec edit;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(1, &tree_handle)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	words_oop = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isWords(words_oop) || interpreterProxy->byteSizeOf(words_oop) != 9 * 4) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	w = (const uint32_t *)interpreterProxy->firstIndexableField(words_oop);
	if (!w) return interpreterProxy->primitiveFailFor(PrimErrBadArgument);

	edit.start_byte = w[0];
	edit.old_end_byte = w[1];
	edit.new_end_byte = w[2];
	edit.start_row = w[3];
	edit.start_col = w[4];
	edit.old_end_row = w[5];
	edit.old_end_col = w[6];
	edit.new_end_row = w[7];
	edit.new_end_col = w[8];

	rc = ts_engine_tree_edit(tree_handle, &edit);
	if (rc != 0) return failEngineError(rc);
	return interpreterProxy->methodReturnValue(interpreterProxy->trueObject());
}

/* primitiveTreeChangedRanges: oldTreeHandle newTree: newTreeHandle maxRanges: maxRanges
 *   -> Array(3): { status, count, rangesBitmapOrNil } */
EXPORT(sqInt)
primitiveTreeChangedRanges(void)
{
	uint64_t old_h, new_h;
	uint32_t max_ranges;
	ts_ranges_result res;
	sqInt ans, bm;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(2, &old_h) || !readU64At(1, &new_h) || !readU32At(0, &max_ranges)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_tree_changed_ranges(old_h, new_h, max_ranges, &res);
	if (rc != 0) return failEngineError(rc);

	ans = allocArray(3);
	bm = (res.status == TS_STATUS_OK)
		? allocBitmap(res.words, res.word_count)
		: interpreterProxy->nilObject();
	ts_engine_free_buf(res.words);

	if (!ans || !bm) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	putInt(ans, 0, (uint64_t)res.status);
	putInt(ans, 1, res.range_count);
	putObj(ans, 2, bm);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveTreeTape: treeHandle flags: flags startByte: sb endByte: eb maxNodes: mn maxDepth: md
 *   -> Array(4): { status, nodeCount, hasError, tapeBitmapOrNil } */
EXPORT(sqInt)
primitiveTreeTape(void)
{
	uint64_t tree_h;
	uint32_t flags, sb, eb, mn, md;
	ts_tape_result res;
	sqInt ans, bm;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 6) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(5, &tree_h) ||
	    !readU32At(4, &flags) ||
	    !readU32At(3, &sb) ||
	    !readU32At(2, &eb) ||
	    !readU32At(1, &mn) ||
	    !readU32At(0, &md)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	if (eb < sb) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_tree_tape(tree_h, flags, sb, eb, mn, md, &res);
	if (rc != 0) return failEngineError(rc);

	ans = allocArray(4);
	bm = (res.status == TS_STATUS_OK)
		? allocBitmap(res.words, res.word_count)
		: interpreterProxy->nilObject();
	ts_engine_free_buf(res.words);

	if (!ans || !bm) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	putInt(ans, 0, (uint64_t)res.status);
	putInt(ans, 1, res.node_count);
	putBool(ans, 2, res.has_error);
	putObj(ans, 3, bm);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveTreeSExp: treeHandle maxBytes: maxBytes
 *   -> Array(2): { status, sexpByteArrayOrNil } */
EXPORT(sqInt)
primitiveTreeSExp(void)
{
	uint64_t tree_h;
	uint32_t max_bytes;
	ts_sexp_result res;
	sqInt ans, ba;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(1, &tree_h) || !readU32At(0, &max_bytes)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_tree_sexp(tree_h, max_bytes, &res);
	if (rc != 0) return failEngineError(rc);

	ans = allocArray(2);
	ba = (res.status == TS_STATUS_OK)
		? allocByteArray(res.bytes, res.byte_len)
		: interpreterProxy->nilObject();
	ts_engine_free_buf(res.bytes);

	if (!ans || !ba) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	putInt(ans, 0, (uint64_t)res.status);
	putObj(ans, 1, ba);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveTreeNodeAt: treeHandle startByte: sb endByte: eb namedOnly: boolOrInt
 *   -> Bitmap(10) or nil */
EXPORT(sqInt)
primitiveTreeNodeAt(void)
{
	uint64_t tree_h;
	uint32_t sb, eb;
	sqInt named_oop;
	int named_only;
	int found = 0;
	uint32_t rec[TS_TAPE_STRIDE];
	int rc;

	if (interpreterProxy->methodArgumentCount() != 4) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(3, &tree_h) || !readU32At(2, &sb) || !readU32At(1, &eb)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	named_oop = interpreterProxy->stackValue(0);
	if (named_oop == interpreterProxy->trueObject()) {
		named_only = 1;
	} else if (named_oop == interpreterProxy->falseObject()) {
		named_only = 0;
	} else {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_tree_node_at(tree_h, sb, eb, named_only, &found, rec);
	if (rc != 0) return failEngineError(rc);
	if (!found) {
		return interpreterProxy->methodReturnValue(interpreterProxy->nilObject());
	}
	{
		sqInt bm = allocBitmap(rec, TS_TAPE_STRIDE);
		if (!bm) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
		return interpreterProxy->methodReturnValue(bm);
	}
}

/* primitiveTreeFree: treeHandle -> true */
EXPORT(sqInt)
primitiveTreeFree(void)
{
	uint64_t handle;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(0, &handle)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_tree_free(handle);
	if (rc != 0) return failEngineError(rc);
	return interpreterProxy->methodReturnValue(interpreterProxy->trueObject());
}

/* primitiveQueryCompile: langName pattern: patternBytes
 *   -> Array(6): { status, queryHandleOrZero, errorOffset, errorType, patternCount, captureNamesNulOrNil } */
EXPORT(sqInt)
primitiveQueryCompile(void)
{
	const uint8_t *lang_ptr, *pat_ptr;
	size_t lang_len, pat_len;
	ts_query_compile_result res;
	sqInt ans, ba;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readBytesAt(1, &lang_ptr, &lang_len) || !readBytesAt(0, &pat_ptr, &pat_len)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_query_compile((const char *)lang_ptr, lang_len, pat_ptr, pat_len, &res);
	if (rc != 0) return failEngineError(rc);

	ans = allocArray(6);
	ba = (res.status == TS_STATUS_OK)
		? allocByteArray(res.capture_names_nul, res.capture_names_len)
		: interpreterProxy->nilObject();
	ts_engine_free_buf(res.capture_names_nul);

	if (!ans || !ba) {
		if (res.status == TS_STATUS_OK && res.query_handle != 0) {
			(void)ts_engine_query_free(res.query_handle);
		}
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	putInt(ans, 0, (uint64_t)res.status);
	putInt(ans, 1, res.query_handle);
	putInt(ans, 2, res.error_offset);
	putInt(ans, 3, res.error_type);
	putInt(ans, 4, res.pattern_count);
	putObj(ans, 5, ba);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveQueryExec: queryHandle tree: treeHandle source: bytesOrNil
 *                    startByte: sb endByte: eb flags: flags maxCaptures: maxCap
 *   -> Array(4): { status, captureCount, didExceedMatchLimit, capturesBitmapOrNil } */
EXPORT(sqInt)
primitiveQueryExec(void)
{
	uint64_t query_h, tree_h;
	const uint8_t *src_ptr = NULL;
	size_t src_len = 0;
	uint32_t sb, eb, flags, max_cap;
	sqInt src_oop;
	ts_query_exec_result res;
	sqInt ans, bm;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 7) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(6, &query_h) || !readU64At(5, &tree_h) ||
	    !readU32At(3, &sb) || !readU32At(2, &eb) ||
	    !readU32At(1, &flags) || !readU32At(0, &max_cap)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	src_oop = interpreterProxy->stackValue(4);
	if (src_oop != interpreterProxy->nilObject()) {
		if (!readBytesAt(4, &src_ptr, &src_len)) {
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
	}
	rc = ts_engine_query_exec(query_h, tree_h, src_ptr, src_len, sb, eb, flags, max_cap, &res);
	if (rc != 0) return failEngineError(rc);

	ans = allocArray(4);
	bm = (res.status == TS_STATUS_OK)
		? allocBitmap(res.words, res.word_count)
		: interpreterProxy->nilObject();
	ts_engine_free_buf(res.words);

	if (!ans || !bm) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	putInt(ans, 0, (uint64_t)res.status);
	putInt(ans, 1, res.capture_count);
	putBool(ans, 2, res.did_exceed_match_limit);
	putObj(ans, 3, bm);
	return interpreterProxy->methodReturnValue(ans);
}

/* primitiveQueryFree: queryHandle -> true */
EXPORT(sqInt)
primitiveQueryFree(void)
{
	uint64_t handle;
	int rc;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	if (!readU64At(0, &handle)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	rc = ts_engine_query_free(handle);
	if (rc != 0) return failEngineError(rc);
	return interpreterProxy->methodReturnValue(interpreterProxy->trueObject());
}

/* primitiveFreeAll -> true */
EXPORT(sqInt)
primitiveFreeAll(void)
{
	if (interpreterProxy->methodArgumentCount() != 0) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	ts_engine_free_all();
	return interpreterProxy->methodReturnValue(interpreterProxy->trueObject());
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "TreeSitterPlugin";
void* TreeSitterPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveFreeAll\000\000", (void*)primitiveFreeAll},
	{(void*)_m, "primitiveInfo\000\000", (void*)primitiveInfo},
	{(void*)_m, "primitiveLanguageInfo\000\000", (void*)primitiveLanguageInfo},
	{(void*)_m, "primitiveParseOneShot\000\000", (void*)primitiveParseOneShot},
	{(void*)_m, "primitiveParserFree\000\000", (void*)primitiveParserFree},
	{(void*)_m, "primitiveParserNew\000\000", (void*)primitiveParserNew},
	{(void*)_m, "primitiveParserParse\000\000", (void*)primitiveParserParse},
	{(void*)_m, "primitiveQueryCompile\000\000", (void*)primitiveQueryCompile},
	{(void*)_m, "primitiveQueryExec\000\000", (void*)primitiveQueryExec},
	{(void*)_m, "primitiveQueryFree\000\000", (void*)primitiveQueryFree},
	{(void*)_m, "primitiveSetBudgets\000\000", (void*)primitiveSetBudgets},
	{(void*)_m, "primitiveStatistics\000\000", (void*)primitiveStatistics},
	{(void*)_m, "primitiveTreeChangedRanges\000\000", (void*)primitiveTreeChangedRanges},
	{(void*)_m, "primitiveTreeEdit\000\000", (void*)primitiveTreeEdit},
	{(void*)_m, "primitiveTreeFree\000\000", (void*)primitiveTreeFree},
	{(void*)_m, "primitiveTreeNodeAt\000\000", (void*)primitiveTreeNodeAt},
	{(void*)_m, "primitiveTreeSExp\000\000", (void*)primitiveTreeSExp},
	{(void*)_m, "primitiveTreeTape\000\000", (void*)primitiveTreeTape},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* ifdef SQUEAK_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveFreeAllAccessorDepth = 0;
EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitiveLanguageInfoAccessorDepth = 0;
EXPORT(signed char) primitiveParseOneShotAccessorDepth = 0;
EXPORT(signed char) primitiveParserFreeAccessorDepth = 0;
EXPORT(signed char) primitiveParserNewAccessorDepth = 0;
EXPORT(signed char) primitiveParserParseAccessorDepth = 0;
EXPORT(signed char) primitiveQueryCompileAccessorDepth = 0;
EXPORT(signed char) primitiveQueryExecAccessorDepth = 0;
EXPORT(signed char) primitiveQueryFreeAccessorDepth = 0;
EXPORT(signed char) primitiveSetBudgetsAccessorDepth = 0;
EXPORT(signed char) primitiveStatisticsAccessorDepth = 0;
EXPORT(signed char) primitiveTreeChangedRangesAccessorDepth = 0;
EXPORT(signed char) primitiveTreeEditAccessorDepth = 0;
EXPORT(signed char) primitiveTreeFreeAccessorDepth = 0;
EXPORT(signed char) primitiveTreeNodeAtAccessorDepth = 0;
EXPORT(signed char) primitiveTreeSExpAccessorDepth = 0;
EXPORT(signed char) primitiveTreeTapeAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
