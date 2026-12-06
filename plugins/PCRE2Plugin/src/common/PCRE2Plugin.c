/* PCRE2Plugin.c -- the VM side of the PCRE2Plugin: the module functions and
 * the primitives of the package PCRE2 (the Smalltalk repository pcre2.st),
 * which call the engine (src/engine/pc*.c: PCRE2 10.49, the 8-bit library
 * for ByteStrings and ByteArrays, the 32-bit library for WideStrings, both
 * matched in place) through pcEngine.h.  This is the only file of the plugin
 * that includes VM headers, and it never includes a PCRE2 header.
 *
 * The twelve primitives (protocol 1) are the class-side methods of
 * PCRE2Primitives in pcre2.st; docs/PCRE2.md, "Primitive contract", gives
 * each one.  Every primitive checks its arguments in the same order and
 * fails, without writing anything, at the first wrong one:
 *   1. the argument count                       PrimErrBadNumArgs
 *   2. the handle is a SmallInteger             PrimErrBadArgument
 *      and a live code                          PrimErrNotFound
 *   3. the kinds and the exact classes of the objects, the ones the
 *      image passes (glue-2 for what a primitive writes, the same parity
 *      for what it reads), and every object it writes differs from every
 *      other argument (R8)                      PrimErrBadArgument
 *   4. the integers are SmallIntegers in range  PrimErrBadArgument
 *      offsets and resume state in range        PrimErrBadIndex
 *   5. the destinations are mutable             PrimErrNoModification
 *      and large enough                         PrimErrBadArgument
 * The classes (docs/PCRE2.md, "Primitive contract", lists every argument):
 * a pattern, a subject or a replacement is a ByteString, a ByteSymbol or a
 * ByteArray (8-bit units) or a WideString or a WideSymbol (32-bit units);
 * the context and the limits, compile's info, scan's buffer and
 * substitute's state are WordArrays; substitute's dest is a ByteString or a
 * ByteArray for an 8-bit code, a WideString for a 32-bit one; the name
 * table's destination and the bytes of the UTF-8 count and skip are
 * ByteArrays; handles, modes, options, offsets, counts and budgets are
 * SmallIntegers.  Exactly those classes, no subclass: pcre2.st converts
 * anything else before the call (PCRE2Primitives class>>units:).
 * Input word arrays (context, limits, the header's input slots, the
 * substitution state) are copied into C locals before anything is written
 * (R9); the engine checks them again (pc_*_check, then the call itself) and
 * answers misuse as PC_E_* codes (<= -1000), mapped below to failures.
 * Everything else, PCRE2's outcomes included, is an answer.
 *
 * Allocation and GC: only primitiveInfo, primitiveStatistics and
 * primitiveErrorMessage allocate, through instantiateClassindexableSize,
 * which never runs a GC (when eden is full, Spur schedules a scavenge and
 * allocates in old space), after reading everything they need; pointers are
 * stored by storePointerofObjectwithValue into their answer only.  An
 * allocation that answers 0 fails the primitive with PrimErrNoMemory.  The
 * other primitives read their arguments and write into image-allocated
 * objects (the info words, the scan buffer, the substitution's destination
 * and state, the name table's ByteArray): no object moves during a call,
 * and the engine keeps no pointer into object memory after it (SPEC 3.2).
 *
 * Natively it is the shared library libPCRE2Plugin.so (.dylib, .dll), whose
 * module functions, primitives and primitiveXAccessorDepth variables the VM
 * finds with dlsym: this target keeps the default visibility, while PCRE2,
 * sljit (hidden static libraries) and the engine (PC_API) export nothing.
 * In the Emscripten VM it is a builtin plugin (SQUEAK_BUILTIN_PLUGIN): every
 * function is static and the VM finds them through PCRE2Plugin_exports,
 * whose rows cmake/emscripten/genPrimitiveTable.cmake parses line by line
 * (keep the layout: a tab, then {(void*)_m, "name\000\ddd", (void*)fn},).
 * No primitive reads an object inside an argument: every accessor depth is 0.
 */

#include <stdint.h>
#include <string.h>
#include <time.h>

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */

#include "pcEngine.h"

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

/* The answers hold SmallIntegers above 2^30 (handles >= 2^56): a 64-bit VM
   only (cmake refuses the plugin on 32-bit targets).  A C99 static
   assertion (the plugin is compiled as C99, where _Static_assert is an
   extension): */
typedef char pc_sqInt_must_have_64_bits[sizeof(sqInt) == 8 ? 1 : -1];

/* static in both modes: the VM itself defines a global interpreterProxy */
static struct VirtualMachine *interpreterProxy;
static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"PCRE2Plugin (i)";
#else
	"PCRE2Plugin (e)";
#endif

EXPORT(const char*) getModuleName(void);
EXPORT(sqInt) initialiseModule(void);
EXPORT(sqInt) primitiveCompile(void);
EXPORT(sqInt) primitiveErrorMessage(void);
EXPORT(sqInt) primitiveFree(void);
EXPORT(sqInt) primitiveFreeAll(void);
EXPORT(sqInt) primitiveInfo(void);
EXPORT(sqInt) primitiveNameTable(void);
EXPORT(sqInt) primitiveScan(void);
EXPORT(sqInt) primitiveSetBudgets(void);
EXPORT(sqInt) primitiveStatistics(void);
EXPORT(sqInt) primitiveSubstitute(void);
EXPORT(sqInt) primitiveUtf8Count(void);
EXPORT(sqInt) primitiveUtf8Skip(void);
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter);
EXPORT(sqInt) shutdownModule(void);


/*** The module ***/

/* A seed that differs between loads and sessions: the session ID mixed with
 * the clocks and two addresses (as TimSortPlugin's firstId), through
 * splitmix64's finalizer.  The engine draws its handle nonce from it. */
static uint64_t
loadSeed(void)
{
	uint64_t z = (uint64_t)time(NULL) * 0x9E3779B97F4A7C15ull;
	int local = 0;

	z ^= (uint64_t)clock() << 17;
	z ^= (uint64_t)interpreterProxy->getThisSessionID() * 0xD6E8FEB86659FD93ull;
	z ^= (uint64_t)(uintptr_t)&interpreterProxy;
	z ^= (uint64_t)(uintptr_t)&local << 11;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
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
	/* reads PHARO_PCRE2_NO_JIT and probes the JIT, once per load */
	pc_init(loadSeed());
	return 1;
}

EXPORT(sqInt)
shutdownModule(void)
{
	pc_shutdown();
	return 1;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
	    && interpreterProxy->minorVersion() >= VM_PROXY_MINOR;
}




/*** Arguments ***/

#define SMALLINTEGER_MAX ((((sqInt)1) << 60) - 1)

static sqInt
fail(sqInt code)
{
	return interpreterProxy->primitiveFailFor(code);
}

static sqInt
failNoMemory(void)
{
	return fail(PrimErrNoMemory);
}

/* The failure of a PC_E_* code of the engine (SPEC 3.2) */
static sqInt
failEngine(int64_t code)
{
	switch (code) {
	case PC_E_NOTFOUND: return fail(PrimErrNotFound);
	case PC_E_RANGE: return fail(PrimErrBadIndex);
	case PC_E_KIND:
	case PC_E_OPTION:
	case PC_E_BUFFER:
	case PC_E_ALIAS: return fail(PrimErrBadArgument);
	default: return fail(PrimErrGenericFailure);
	}
}

/* Whether an engine answer is misuse (a PC_E_* code) */
static int
isMisuse(int64_t answer)
{
	return answer <= PC_E_NOTFOUND && answer >= PC_E_ALIAS;
}

/* The units of a bytes or words object, read in place (SimdUTFPlugin's
   unitsOf): words is 1 for 32-bit units.  A CompiledMethod is a bytes
   object whose firstIndexableField is NULL: refused (unless empty, which
   it never is). */
typedef struct {
	sqInt oop;
	void *base;
	size_t units;
	int words;
	int isByteArray;	/* a ByteArray (textUnitsOf only) */
} Units;

static int
unitsOf(sqInt oop, int bytesTaken, int wordsTaken, Units *u)
{
	u->oop = oop;
	u->base = NULL;
	u->units = 0;
	u->isByteArray = 0;
	if (interpreterProxy->isIntegerObject(oop)) {
		return 0;
	}
	if (interpreterProxy->isBytes(oop)) {
		u->words = 0;
		u->units = (size_t)interpreterProxy->byteSizeOf(oop);
	} else if (interpreterProxy->isWords(oop)) {
		u->words = 1;
		u->units = (size_t)interpreterProxy->byteSizeOf(oop) / 4;
	} else {
		return 0;
	}
	if (u->words ? !wordsTaken : !bytesTaken) {
		return 0;
	}
	u->base = interpreterProxy->firstIndexableField(oop);
	return u->units == 0 || u->base != NULL;
}

/* The units of oop, whose exact class the caller checked: of 8-bit units
   (words 0: ByteString, ByteArray) or of 32-bit units (words 1: WordArray,
   WideString).  The class decides the format, so isBytes and isWords are
   not asked again: the common classes cost no more proxy calls than
   unitsOf did before the classes were checked. */
static int
knownUnitsOf(sqInt oop, int words, Units *u)
{
	u->oop = oop;
	u->words = words;
	u->isByteArray = 0;
	u->units = (size_t)interpreterProxy->byteSizeOf(oop) / (words ? 4 : 1);
	u->base = interpreterProxy->firstIndexableField(oop);
	return u->units == 0 || u->base != NULL;
}

/* A words object of at least min units */
static int
wordsOf(sqInt oop, size_t min, Units *u)
{
	return unitsOf(oop, 0, 1, u) && u->units >= min;
}

/* A word array, input or output (compile's context and info, the limits
   of scan and substitute, scan's buffer, substitute's state): a WordArray
   exactly, of at least min units (glue-2, as SQLitePlugin's wordsAt).  The
   proxy has no classWordArray, so the class is checked by its name
   (isMemberOf: the exact class, no subclass); any other words object (a
   WideSymbol, a BoxedFloat64, a Bitmap, a WideString) is refused: the glue
   would overwrite an output, and an input of another class is not what the
   image passes. */
static int
wordArrayOf(sqInt oop, size_t min, Units *u)
{
	return wordsOf(oop, min, u) && interpreterProxy->isMemberOf(oop, (char *)"WordArray");
}

/* A word array of the class of known, a WordArray that wordArrayOf
   accepted in the same call: the same check without comparing the class's
   name again (no object moves during a call) */
static int
sameWordArrayOf(sqInt oop, size_t min, const Units *known, Units *u)
{
	return interpreterProxy->fetchClassOf(oop) == interpreterProxy->fetchClassOf(known->oop)
	    && knownUnitsOf(oop, 1, u) && u->units >= min;
}

/* Text read by the engine (a pattern, a subject, a replacement), of the
   classes the image passes: a ByteString (the proxy's classString), a
   ByteArray or a ByteSymbol for 8-bit units, a WideString or a WideSymbol
   for 32-bit units (by name: the proxy has no class for them), exactly, as
   SQLitePlugin's TEXT; a subclass, a LargePositiveInteger, a BoxedFloat64,
   a WordArray, a Bitmap or any other bytes or words object is refused.  The
   common classes are compared first, the names only after them; wideString
   is 0 or the class WideString, known from another argument of the call
   (substitute's 32-bit dest), which spares the name. */
static int
textUnitsOf(sqInt oop, sqInt wideString, Units *u)
{
	sqInt cls = interpreterProxy->fetchClassOf(oop);

	if (cls == interpreterProxy->classString()) {
		return knownUnitsOf(oop, 0, u);
	}
	if (cls == interpreterProxy->classByteArray()) {
		if (!knownUnitsOf(oop, 0, u)) {
			return 0;
		}
		u->isByteArray = 1;
		return 1;
	}
	if (wideString != 0 && cls == wideString) {
		return knownUnitsOf(oop, 1, u);
	}
	if (!unitsOf(oop, 1, 1, u)) {
		return 0;
	}
	return u->words ? interpreterProxy->isMemberOf(oop, (char *)"WideString")
	                      || interpreterProxy->isMemberOf(oop, (char *)"WideSymbol")
	                : interpreterProxy->isMemberOf(oop, (char *)"ByteSymbol");
}

/* A ByteArray exactly (the name table's destination, the bytes of the
   UTF-8 count and skip) */
static int
byteArrayOf(sqInt oop, Units *u)
{
	return interpreterProxy->fetchClassOf(oop) == interpreterProxy->classByteArray() && knownUnitsOf(oop, 0, u);
}

/* Substitute's destination, of the classes the image makes (glue-2): for
   an 8-bit code a ByteString or a ByteArray exactly (never a ByteSymbol or
   a LargePositiveInteger, which the glue would corrupt), for a 32-bit code
   a WideString exactly (never a WideSymbol, a BoxedFloat64, a WordArray) */
static int
destinationOf(sqInt oop, int width, Units *u)
{
	sqInt cls;

	if (width == 32) {
		return unitsOf(oop, 0, 1, u) && interpreterProxy->isMemberOf(oop, (char *)"WideString");
	}
	cls = interpreterProxy->fetchClassOf(oop);
	return (cls == interpreterProxy->classString() || cls == interpreterProxy->classByteArray()) && knownUnitsOf(oop, 0, u);
}

/* A pattern, subject or replacement for the engine */
static pc_text
textOf(const Units *u)
{
	pc_text t;

	t.units = u->base;
	t.length = u->units;
	t.wide = u->words;
	t.isByteArray = u->isByteArray;
	t.readOnly = interpreterProxy->isOopImmutable(u->oop) != 0;
	return t;
}

/* The SmallInteger at the stack offset into *value, or 0 */
static int
smallIntegerAt(int offset, sqInt *value)
{
	sqInt oop = interpreterProxy->stackValue(offset);

	if (!interpreterProxy->isIntegerObject(oop)) {
		return 0;
	}
	*value = interpreterProxy->integerValueOf(oop);
	return 1;
}

/* A SmallInteger in 0 .. 2^32 - 1 (an option word) */
static int
wordAt(int offset, uint32_t *value)
{
	sqInt v;

	if (!smallIntegerAt(offset, &v) || v < 0 || v > (sqInt)UINT32_MAX) {
		return 0;
	}
	*value = (uint32_t)v;
	return 1;
}

/* Step 2 of every primitive that takes a handle: 0 and the code's width
   and pairs, or the failure already set */
static int
handleAt(int offset, int64_t *handle, int *width, uint32_t *pairs)
{
	sqInt h;
	int mode;

	if (!smallIntegerAt(offset, &h)) {
		fail(PrimErrBadArgument);
		return 0;
	}
	*handle = (int64_t)h;
	if (pc_handle_info(*handle, width, &mode, pairs) != 0) {
		fail(PrimErrNotFound);
		return 0;
	}
	return 1;
}


/*** Answers ***/

/* A new instance of cls with size units, or 0 */
static sqInt
instantiate(sqInt cls, size_t size)
{
	return interpreterProxy->instantiateClassindexableSize(cls, (sqInt)size);
}

/* A new ByteString holding s, or 0 */
static sqInt
stringObject(const char *s)
{
	size_t size = s ? strlen(s) : 0;
	sqInt oop = instantiate(interpreterProxy->classString(), size);

	if (oop && size) {
		memcpy(interpreterProxy->firstIndexableField(oop), s, size);
	}
	return oop;
}

static void
put(sqInt array, sqInt index0, sqInt value)
{
	interpreterProxy->storePointerofObjectwithValue(index0, array, value);
}

/* value as a SmallInteger, saturated at SmallInteger maxVal (2^60 - 1) */
static void
putInteger(sqInt array, sqInt index0, uint64_t value)
{
	put(array, index0, interpreterProxy->integerObjectOf(value > (uint64_t)SMALLINTEGER_MAX
		? SMALLINTEGER_MAX : (sqInt)value));
}

static sqInt
answerInteger(int64_t value)
{
	return interpreterProxy->methodReturnValue(interpreterProxy->integerObjectOf((sqInt)value));
}

static sqInt
answerBoolean(int value)
{
	return interpreterProxy->methodReturnValue(value ? interpreterProxy->trueObject()
	                                                 : interpreterProxy->falseObject());
}

/* WebAssembly has no heartbeat thread: the interpreter reads the clock only
 * every 2000 polls (src/common/heartbeat.c), so after a long call the timer
 * and the end of the host's slice (WASM_SLICE_MS) would wait until the image
 * has made that many sends and jumps.  After every scan or substitute call
 * the next poll reads the clock, as the heartbeat thread would have beaten
 * during the call natively: a Delay that came due wakes its process, and the
 * VM returns to the host (the page, the worker) when its slice is over.  Not
 * only after INCOMPLETE: the interpreter (the only engine there) runs a
 * search unwindowed, so one call can last up to n x T(L) and end with END,
 * FULL or a PCRE2 error too (glue-1).  The cost is one clock read per call
 * (tests/wasm/lanes/87-pcre2.sh, slice).  Natively nothing. */
static void
sliceOver(int status)
{
	(void)status;
#if defined(__EMSCRIPTEN__)
	ioHeartbeatPollCountdown = 0;
#endif
}


/*** The primitives ***/

/*	PCRE2Primitives class>>primInfo
	<primitive: 'primitiveInfo' module: 'PCRE2Plugin' error: ec>
	Answer an Array of 19: { protocol. 'PCRE2Plugin 1.0'. PCRE2's version.
	'native' or 'emscripten'. JIT state (0 works, 1 no executable memory,
	2 not built, 3 disabled by PHARO_PCRE2_NO_JIT). JIT target. Unicode
	version. LINK_SIZE. match limit. depth limit. heap limit (KiB). time slice
	(ms). JIT stack maximum (KiB). maximum pattern length (code units).
	compiled budget (bytes). transient budget (bytes). maximum handles.
	parentheses nesting cap. compile stack guard (KiB) }.  Every value is a
	SmallInteger or a ByteString. */
EXPORT(sqInt)
primitiveInfo(void)
{
	pc_info_t info;
	const char *strings[5];
	sqInt answer, oops[5];
	int i;

	if (interpreterProxy->methodArgumentCount() != 0) {
		return fail(PrimErrBadNumArgs);
	}
	pc_info(&info);
	strings[0] = info.pluginVersion;
	strings[1] = info.pcre2Version;
	strings[2] = info.platform;
	strings[3] = info.jitTarget;
	strings[4] = info.unicodeVersion;
	if (!(answer = instantiate(interpreterProxy->classArray(), PC_INFO_SLOTS))) {
		return failNoMemory();
	}
	for (i = 0; i < 5; i++) {
		if (!(oops[i] = stringObject(strings[i]))) {
			return failNoMemory();
		}
	}
	putInteger(answer, 0, info.protocol);
	put(answer, 1, oops[0]);
	put(answer, 2, oops[1]);
	put(answer, 3, oops[2]);
	putInteger(answer, 4, info.jitState);
	put(answer, 5, oops[3]);
	put(answer, 6, oops[4]);
	putInteger(answer, 7, info.linkSize);
	putInteger(answer, 8, info.matchLimit);
	putInteger(answer, 9, info.depthLimit);
	putInteger(answer, 10, info.heapLimitKiB);
	putInteger(answer, 11, info.timeSliceMs);
	putInteger(answer, 12, info.jitStackMaxKiB);
	putInteger(answer, 13, info.maxPatternLength);
	putInteger(answer, 14, info.compiledBudget);
	putInteger(answer, 15, info.transientBudget);
	putInteger(answer, 16, info.maxHandles);
	putInteger(answer, 17, info.parensCap);
	putInteger(answer, 18, info.stackGuardKiB);
	return interpreterProxy->methodReturnValue(answer);
}

/*	PCRE2Primitives class>>primStatistics
	<primitive: 'primitiveStatistics' module: 'PCRE2Plugin' error: ec>
	Answer an Array of 20 SmallIntegers: live handles, live compiled bytes,
	live JIT bytes, transient live bytes, transient peak bytes, compiles,
	compile errors, codes with JIT, JIT compile failures, scan and
	substitute calls, matches found, JIT stack retries, interpreter
	fallbacks, widened subjects, INCOMPLETE answers, budget refusals,
	handles freed, stale lookups, window retries, plugin bugs (saturated at
	SmallInteger maxVal). */
EXPORT(sqInt)
primitiveStatistics(void)
{
	uint64_t stats[PC_STAT_SLOTS];
	sqInt answer;
	int i;

	if (interpreterProxy->methodArgumentCount() != 0) {
		return fail(PrimErrBadNumArgs);
	}
	pc_stats(stats);
	if (!(answer = instantiate(interpreterProxy->classArray(), PC_STAT_SLOTS))) {
		return failNoMemory();
	}
	for (i = 0; i < PC_STAT_SLOTS; i++) {
		putInteger(answer, i, stats[i]);
	}
	return interpreterProxy->methodReturnValue(answer);
}

/*	PCRE2Primitives class>>primCompile: pattern mode: mode options: options
		context: contextWords info: infoWords
	<primitive: 'primitiveCompile' module: 'PCRE2Plugin' error: ec>
	pattern: a ByteString, ByteSymbol or ByteArray, or a WideString or
	WideSymbol (exactly); mode: 0 latin1, 1 utf8, 2 wide, 3 utf32; options:
	PCRE2's compile option bits the plugin allows; contextWords: a WordArray
	(exactly) of at least 8 units (newline, bsr, max pattern length,
	parentheses nesting limit, extra options, JIT, 0, 0);
	infoWords: a mutable WordArray (exactly) of at least 16 units, distinct
	from pattern and contextWords, written at return.  Answer a handle
	(>= 2^56), or a status: 1 over budget, 2 table full, 3 not
	representable, PCRE2's compile error 101..220, or a negative UTF code. */
EXPORT(sqInt)
primitiveCompile(void)
{
	Units pattern, context, info;
	uint32_t ctx[PC_CONTEXT_WORDS], out[PC_INFO_WORDS], options;
	sqInt mode;
	pc_text text;
	int64_t answer;

	if (interpreterProxy->methodArgumentCount() != 5) {
		return fail(PrimErrBadNumArgs);
	}
	if (!wordArrayOf(interpreterProxy->stackValue(0), 0, &info)
	    || !sameWordArrayOf(interpreterProxy->stackValue(1), PC_CONTEXT_WORDS, &info, &context)
	    || !textUnitsOf(interpreterProxy->stackValue(4), 0, &pattern)
	    || info.oop == pattern.oop || info.oop == context.oop) {
		return fail(PrimErrBadArgument);
	}
	if (!smallIntegerAt(3, &mode) || !wordAt(2, &options)) {
		return fail(PrimErrBadArgument);
	}
	if (mode < 0 || mode > PC_MODE_UTF32) {
		mode = -1;	/* the engine answers PC_E_OPTION */
	}
	memcpy(ctx, context.base, sizeof ctx);
	text = textOf(&pattern);
	if ((answer = pc_compile_check(&text, (int)mode, options, ctx)) != 0) {
		return failEngine(answer);
	}
	if (interpreterProxy->isOopImmutable(info.oop)) {
		return fail(PrimErrNoModification);
	}
	if (info.units < PC_INFO_WORDS) {
		return fail(PrimErrBadArgument);
	}
	answer = pc_compile(&text, (int)mode, options, ctx, out);
	if (isMisuse(answer)) {
		return failEngine(answer);
	}
	memcpy(info.base, out, sizeof out);
	return answerInteger(answer);
}

/*	PCRE2Primitives class>>primScan: handle subject: subject from: start
		options: matchOptions limits: limitsWords max: maxMatches into: buffer
	<primitive: 'primitiveScan' module: 'PCRE2Plugin' error: ec>
	Find up to maxMatches matches of the code in subject (of the classes of
	a pattern, bytes only for an 8-bit code) from start (0-based code
	units): the records from buffer[12] (pairs of offsets per match), the
	header buffer[0..11] written at return (its slots [6], window size, and
	[8], resume flag, are read at entry).  limitsWords: a WordArray
	(exactly) of at least 8 units, read at entry.  buffer: a mutable
	WordArray (exactly) of at least 12 + maxMatches * 2 * pairs units,
	distinct from subject and limitsWords.  Answer 0 END, 1 FULL,
	2 INCOMPLETE, or a negative PCRE2 code. */
EXPORT(sqInt)
primitiveScan(void)
{
	Units subject, limits, buffer;
	uint32_t lim[PC_LIMIT_WORDS], headerIn[PC_HEADER_WORDS], options, pairs;
	sqInt start, max;
	size_t from, need;
	int64_t handle;
	pc_text text;
	int width, status;

	if (interpreterProxy->methodArgumentCount() != 7) {
		return fail(PrimErrBadNumArgs);
	}
	if (!handleAt(6, &handle, &width, &pairs)) {
		return 0;
	}
	if (!wordArrayOf(interpreterProxy->stackValue(0), PC_HEADER_WORDS, &buffer)
	    || !sameWordArrayOf(interpreterProxy->stackValue(2), PC_LIMIT_WORDS, &buffer, &limits)
	    || !textUnitsOf(interpreterProxy->stackValue(5), 0, &subject)
	    || buffer.oop == subject.oop || buffer.oop == limits.oop
	    || (width == 8 && subject.words)) {
		return fail(PrimErrBadArgument);
	}
	if (!smallIntegerAt(4, &start) || !wordAt(3, &options) || !smallIntegerAt(1, &max)
	    || max < 1 || max > PC_MAX_MATCHES) {
		return fail(PrimErrBadArgument);
	}
	/* out of range: the engine answers PC_E_RANGE after its other checks */
	from = start < 0 || (usqInt)start > subject.units ? SIZE_MAX : (size_t)start;
	memcpy(lim, limits.base, sizeof lim);
	memcpy(headerIn, buffer.base, sizeof headerIn);
	text = textOf(&subject);
	if ((status = pc_scan_check(handle, &text, from, options, lim, (uint32_t)max, headerIn, &need)) != 0) {
		return failEngine(status);
	}
	if (interpreterProxy->isOopImmutable(buffer.oop)) {
		return fail(PrimErrNoModification);
	}
	if (buffer.units < need) {
		return fail(PrimErrBadArgument);
	}
	status = pc_scan(handle, &text, from, options, lim, (uint32_t)max, headerIn, buffer.base, buffer.units);
	if (isMisuse(status)) {
		return failEngine(status);
	}
	sliceOver(status);
	return answerInteger(status);
}

/*	PCRE2Primitives class>>primSubstitute: handle subject: subject
		replacement: replacement options: options limits: limitsWords
		into: dest state: stateWords
	<primitive: 'primitiveSubstitute' module: 'PCRE2Plugin' error: ec>
	Replace the matches of the code in subject with PCRE2's expansion of
	replacement (both of the classes of a pattern, bytes only for an 8-bit
	code; limitsWords a WordArray, exactly), into dest (a ByteString or a
	ByteArray for an 8-bit code, a WideString for a 32-bit one, exactly),
	resuming from stateWords (a mutable WordArray, exactly, of at least 12
	units, read at entry, written at return).  dest and stateWords differ
	from each other and from every other argument.  Answer 0 END (dest[0,
	state[3]) is the result), 1 OVERFLOW (grow dest to at least state[3] +
	state[5], keep what is written, call again), 2 INCOMPLETE (call again),
	or a negative PCRE2 code. */
EXPORT(sqInt)
primitiveSubstitute(void)
{
	Units subject, replacement, limits, dest, state;
	uint32_t lim[PC_LIMIT_WORDS], stateIn[PC_STATE_WORDS], stateOut[PC_STATE_WORDS], options, pairs;
	int64_t handle;
	pc_text text, repl;
	sqInt wideString;
	int width, status;

	if (interpreterProxy->methodArgumentCount() != 7) {
		return fail(PrimErrBadNumArgs);
	}
	if (!handleAt(6, &handle, &width, &pairs)) {
		return 0;
	}
	/* the destination first: for a 32-bit code its class is WideString,
	   which spares the name of a WideString subject or replacement */
	if (!destinationOf(interpreterProxy->stackValue(1), width, &dest)) {
		return fail(PrimErrBadArgument);
	}
	wideString = width == 32 ? interpreterProxy->fetchClassOf(dest.oop) : 0;
	if (!wordArrayOf(interpreterProxy->stackValue(0), PC_STATE_WORDS, &state)
	    || !sameWordArrayOf(interpreterProxy->stackValue(2), PC_LIMIT_WORDS, &state, &limits)
	    || !textUnitsOf(interpreterProxy->stackValue(5), wideString, &subject)
	    || !textUnitsOf(interpreterProxy->stackValue(4), wideString, &replacement)
	    || dest.oop == subject.oop || dest.oop == replacement.oop || dest.oop == limits.oop
	    || dest.oop == state.oop || state.oop == subject.oop || state.oop == replacement.oop
	    || state.oop == limits.oop || (width == 8 && (subject.words || replacement.words))) {
		return fail(PrimErrBadArgument);
	}
	if (!wordAt(3, &options)) {
		return fail(PrimErrBadArgument);
	}
	memcpy(lim, limits.base, sizeof lim);
	memcpy(stateIn, state.base, sizeof stateIn);
	text = textOf(&subject);
	repl = textOf(&replacement);
	if ((status = pc_substitute_check(handle, &text, &repl, options, lim, dest.units, stateIn)) != 0) {
		return failEngine(status);
	}
	if (interpreterProxy->isOopImmutable(dest.oop) || interpreterProxy->isOopImmutable(state.oop)) {
		return fail(PrimErrNoModification);
	}
	status = pc_substitute(handle, &text, &repl, options, lim, dest.base, dest.units, stateIn, stateOut);
	if (isMisuse(status)) {
		return failEngine(status);
	}
	memcpy(state.base, stateOut, sizeof stateOut);
	sliceOver(status);
	return answerInteger(status);
}

/*	PCRE2Primitives class>>primFree: handle
	<primitive: 'primitiveFree' module: 'PCRE2Plugin' error: ec>
	Free the code: true when a live code was freed, false otherwise (a
	stale, freed or forged handle). */
EXPORT(sqInt)
primitiveFree(void)
{
	sqInt handle;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return fail(PrimErrBadNumArgs);
	}
	if (!smallIntegerAt(0, &handle)) {
		return fail(PrimErrBadArgument);
	}
	return answerBoolean(pc_free((int64_t)handle));
}

/*	PCRE2Primitives class>>primFreeAll
	<primitive: 'primitiveFreeAll' module: 'PCRE2Plugin' error: ec>
	Free every code; every handle becomes stale (a new nonce).  Answer the
	number of codes freed. */
EXPORT(sqInt)
primitiveFreeAll(void)
{
	if (interpreterProxy->methodArgumentCount() != 0) {
		return fail(PrimErrBadNumArgs);
	}
	return answerInteger(pc_free_all());
}

/*	PCRE2Primitives class>>primNameTable: handle into: aByteArray
	<primitive: 'primitiveNameTable' module: 'PCRE2Plugin' error: ec>
	Copy PCRE2's name table of the code into aByteArray (a mutable ByteArray,
	exactly): 8-bit entries are a big-endian 2-byte group number then the
	NUL-terminated name, 32-bit entries native-endian uint32 units, the
	group number first.  Answer the bytes written. */
EXPORT(sqInt)
primitiveNameTable(void)
{
	Units bytes;
	uint32_t pairs;
	int64_t handle;
	size_t written;
	int width, status;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return fail(PrimErrBadNumArgs);
	}
	if (!handleAt(1, &handle, &width, &pairs)) {
		return 0;
	}
	/* a ByteArray exactly (SPEC 3.9.6): the raw table must not land in a
	   ByteString, a LargePositiveInteger or another bytes object (glue-2) */
	if (!byteArrayOf(interpreterProxy->stackValue(0), &bytes)) {
		return fail(PrimErrBadArgument);
	}
	if (interpreterProxy->isOopImmutable(bytes.oop)) {
		return fail(PrimErrNoModification);
	}
	if ((status = pc_name_table(handle, bytes.base, bytes.units, &written)) != 0) {
		return failEngine(status);
	}
	return answerInteger((int64_t)written);
}

/*	PCRE2Primitives class>>primErrorMessage: code
	<primitive: 'primitiveErrorMessage' module: 'PCRE2Plugin' error: ec>
	Answer a new ByteString with PCRE2's message for a compile or match
	error code, or nil for a code PCRE2 does not know. */
EXPORT(sqInt)
primitiveErrorMessage(void)
{
	char message[256];
	sqInt code, answer;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return fail(PrimErrBadNumArgs);
	}
	if (!smallIntegerAt(0, &code)) {
		return fail(PrimErrBadArgument);
	}
	if (code < -100000 || code > 100000 || pc_error_message((int)code, message, sizeof message) < 0) {
		return interpreterProxy->methodReturnValue(interpreterProxy->nilObject());
	}
	if (!(answer = stringObject(message))) {
		return failNoMemory();
	}
	return interpreterProxy->methodReturnValue(answer);
}

/*	PCRE2Primitives class>>primUtf8Count: bytes from: a to: b
	<primitive: 'primitiveUtf8Count' module: 'PCRE2Plugin' error: ec>
	Answer the number of UTF-8 characters of bytes[a, b) (bytes a ByteArray
	exactly; 0-based, 0 <= a <= b <= size): valid sequences, and each byte
	that does not start one. */
EXPORT(sqInt)
primitiveUtf8Count(void)
{
	Units bytes;
	sqInt a, b;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return fail(PrimErrBadNumArgs);
	}
	if (!byteArrayOf(interpreterProxy->stackValue(2), &bytes)) {
		return fail(PrimErrBadArgument);
	}
	if (!smallIntegerAt(1, &a) || !smallIntegerAt(0, &b)) {
		return fail(PrimErrBadArgument);
	}
	if (a < 0 || a > b || (usqInt)b > bytes.units) {
		return fail(PrimErrBadIndex);
	}
	return answerInteger((int64_t)pc_utf8_count((const uint8_t *)bytes.base + a, (size_t)(b - a)));
}

/*	PCRE2Primitives class>>primUtf8Skip: bytes from: a count: n
	<primitive: 'primitiveUtf8Skip' module: 'PCRE2Plugin' error: ec>
	Answer the byte offset after skipping n UTF-8 characters of bytes (a
	ByteArray exactly) from a (0-based; stops at the end). */
EXPORT(sqInt)
primitiveUtf8Skip(void)
{
	Units bytes;
	sqInt a, n;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return fail(PrimErrBadNumArgs);
	}
	if (!byteArrayOf(interpreterProxy->stackValue(2), &bytes)) {
		return fail(PrimErrBadArgument);
	}
	if (!smallIntegerAt(1, &a) || !smallIntegerAt(0, &n) || n < 0) {
		return fail(PrimErrBadArgument);
	}
	if (a < 0 || (usqInt)a > bytes.units) {
		return fail(PrimErrBadIndex);
	}
	return answerInteger((int64_t)pc_utf8_skip(bytes.base, bytes.units, (size_t)a, (size_t)n));
}

/*	PCRE2Primitives class>>primSetBudgetsCompiled: c transient: t
	<primitive: 'primitiveSetBudgets' module: 'PCRE2Plugin' error: ec>
	Set the compiled and transient budgets in bytes (0: the default;
	clamped to the caps).  Answer true. */
EXPORT(sqInt)
primitiveSetBudgets(void)
{
	sqInt compiled, transient;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return fail(PrimErrBadNumArgs);
	}
	if (!smallIntegerAt(1, &compiled) || !smallIntegerAt(0, &transient) || compiled < 0 || transient < 0) {
		return fail(PrimErrBadArgument);
	}
	pc_set_budgets((uint64_t)compiled, (uint64_t)transient);
	return answerBoolean(1);
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "PCRE2Plugin";
void* PCRE2Plugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveCompile\000\000", (void*)primitiveCompile},
	{(void*)_m, "primitiveErrorMessage\000\000", (void*)primitiveErrorMessage},
	{(void*)_m, "primitiveFree\000\000", (void*)primitiveFree},
	{(void*)_m, "primitiveFreeAll\000\000", (void*)primitiveFreeAll},
	{(void*)_m, "primitiveInfo\000\000", (void*)primitiveInfo},
	{(void*)_m, "primitiveNameTable\000\000", (void*)primitiveNameTable},
	{(void*)_m, "primitiveScan\000\000", (void*)primitiveScan},
	{(void*)_m, "primitiveSetBudgets\000\000", (void*)primitiveSetBudgets},
	{(void*)_m, "primitiveStatistics\000\000", (void*)primitiveStatistics},
	{(void*)_m, "primitiveSubstitute\000\000", (void*)primitiveSubstitute},
	{(void*)_m, "primitiveUtf8Count\000\000", (void*)primitiveUtf8Count},
	{(void*)_m, "primitiveUtf8Skip\000\000", (void*)primitiveUtf8Skip},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* ifdef SQUEAK_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveCompileAccessorDepth = 0;
EXPORT(signed char) primitiveErrorMessageAccessorDepth = 0;
EXPORT(signed char) primitiveFreeAccessorDepth = 0;
EXPORT(signed char) primitiveFreeAllAccessorDepth = 0;
EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitiveNameTableAccessorDepth = 0;
EXPORT(signed char) primitiveScanAccessorDepth = 0;
EXPORT(signed char) primitiveSetBudgetsAccessorDepth = 0;
EXPORT(signed char) primitiveStatisticsAccessorDepth = 0;
EXPORT(signed char) primitiveSubstituteAccessorDepth = 0;
EXPORT(signed char) primitiveUtf8CountAccessorDepth = 0;
EXPORT(signed char) primitiveUtf8SkipAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
