/* PCRE2Plugin.c -- the VM side of the PCRE2Plugin: the module functions and
 * the primitives of the package PCRE2 (the Smalltalk repository pcre2.st),
 * which call the engine (src/engine/pc*.c: PCRE2 10.49, the 8-bit library
 * for ByteStrings and ByteArrays, the 32-bit library for WideStrings, both
 * matched in place) through pcEngine.h.  This is the only file of the plugin
 * that includes VM headers, and it never includes a PCRE2 header.
 *
 * The sixteen primitives (protocol 1: the twelve of the first version, the
 * callouts' enumerate and the callback kit's three) are the class-side methods of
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
 * primitiveScanCallouts (the scans with callouts, with an operation of the
 * callback kit) and the kit's primitiveCallbackResume read objects inside their
 * arguments (the op's slots, op.buffers' slots): accessor depth 2; every
 * other accessor depth is 0.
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

#include "cbkGlue.h"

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
EXPORT(sqInt) primitiveCallbackClose(void);
EXPORT(sqInt) primitiveCallbackInfo(void);
EXPORT(sqInt) primitiveCallbackResume(void);
EXPORT(sqInt) primitiveCalloutEnumerate(void);
EXPORT(sqInt) primitiveCompile(void);
EXPORT(sqInt) primitiveErrorMessage(void);
EXPORT(sqInt) primitiveFree(void);
EXPORT(sqInt) primitiveFreeAll(void);
EXPORT(sqInt) primitiveInfo(void);
EXPORT(sqInt) primitiveNameTable(void);
EXPORT(sqInt) primitiveScan(void);
EXPORT(sqInt) primitiveScanCallouts(void);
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

static const cbk_kind_config *const kitKinds[1];   /* the kit's kind of this plugin: the scan with callouts */

EXPORT(sqInt)
initialiseModule(void)
{
	/* reads PHARO_PCRE2_NO_JIT and probes the JIT, once per load */
	pc_init(loadSeed());
	cbk_declare_kinds(kitKinds, 1);
	return 1;
}

/* The class WideString, once an object of it was found by name: then
   compared by identity, as classString is, right after it and before the
   format (agy's review of workflow 5, cbkit A2: the name's comparison and
   the format's tests at every scan of a WideString cost 3 to 4 % on short
   searches).  A GC root of the VM (addGCRoot), so that it follows the
   class when a compaction moves it; 0 until then. */
static sqInt wideStringClass;
static int wideStringRooted;

/* Refused while a scan with callouts is live: its stack runs the plugin */
EXPORT(sqInt)
shutdownModule(void)
{
	if (!cbk_shutdown()) {
		return 0;
	}
	pc_shutdown();
	if (wideStringRooted) {
		interpreterProxy->removeGCRoot(&wideStringClass);
		wideStringRooted = 0;
		wideStringClass = 0;
	}
	return 1;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
	    && interpreterProxy->minorVersion() >= VM_PROXY_MINOR
	    && cbk_init(interpreterProxy);
}

/* primCallbackClose: anOp, primCallbackInfo, primCallbackResume: anOp
   answer: anObject: the callback kit's (SPEC 4.2, 4.6) */
CBK_PRIMITIVES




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

/* Whether oop, a words object of class cls, is a WideString exactly */
static int
isWideString(sqInt oop, sqInt cls)
{
	if (wideStringRooted && cls == wideStringClass) {
		return 1;
	}
	if (!interpreterProxy->isMemberOf(oop, (char *)"WideString")) {
		return 0;
	}
	if (!wideStringRooted) {
		/* an oop in the variable before it is a root */
		wideStringClass = cls;
		wideStringRooted = interpreterProxy->addGCRoot(&wideStringClass) != 0;
	}
	return 1;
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
	if (wideStringRooted && cls == wideStringClass) {
		/* a WideString, once one was found by name: no name, no format test */
		return knownUnitsOf(oop, 1, u);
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
	return u->words ? isWideString(oop, cls) || interpreterProxy->isMemberOf(oop, (char *)"WideSymbol")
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
	sqInt cls = interpreterProxy->fetchClassOf(oop);

	if (width == 32) {
		if (wideStringRooted && cls == wideStringClass) {
			return knownUnitsOf(oop, 1, u);
		}
		return unitsOf(oop, 0, 1, u) && isWideString(oop, cls);
	}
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

/*** Callouts (Phase 2 SPEC 4.5, WP-D6): a scan whose callouts ask the image ***/

/* A scan with callouts is one operation of the callback kit (a scan of the
 * image's PCRE2MatchContext with a callout block): the engine matches on the
 * operation's stack (512 KiB) with a match context, match data and JIT
 * stack of its own (pc_scan_callouts), never windowed (DC-32), over a C copy
 * of the subject (R-K4: the image runs between two callouts, and the
 * subject may move); every callout makes a request of tag 1 (the match
 * context's registry has the callout block at 1) whose answer, an Integer
 * of int32, goes back to PCRE2 (0 go on, > 0 fail here, < 0 end the match
 * with that code; an aborted operation answers PCRE2_ERROR_CALLOUT -37).
 * The records go into a C buffer and, at the end of the scan on the
 * operation's stack, where no block runs any more, into the buffer of the
 * first send (op.buffers; checked mutable and large enough at every resume
 * by scanDestinationsValid). */

#define PC_KIT_STACK ((size_t)512 << 10)
#define PC_CALLOUT_TAG 1
#define PC_LOCAL_INTS 32

typedef struct {
	int64_t handle;
	pc_text text;           /* .units: the subject in the object, read before the first switch only; then the copy */
	void *copy;             /* the C copy of the subject, the op's */
	size_t from, need, unitBytes;
	uint32_t options, max, mode;
	uint32_t lim[PC_LIMIT_WORDS], headerIn[PC_HEADER_WORDS];
	uint32_t *records;      /* need units, the op's */
	int status;
	int written;            /* the records (or the header of none) reached the buffer */
	int budget;             /* the copy and the records were over the transient budget */
	cbk_op *op;
} ScanOp;

static sqInt scanFinishFor(int64_t opIndex, int result);

/* The buffer of a live scan before each resume (VM stack): still a mutable
   WordArray large enough for the records */
static int
scanDestinationsValid(const void *state, int64_t buffers, int64_t wideProto)
{
	const ScanOp *s = state;
	sqInt buffer = interpreterProxy->fetchPointerofObject(0, (sqInt)buffers);

	(void)wideProto;
	return interpreterProxy->isWords(buffer) && !interpreterProxy->isOopImmutable(buffer)
	       && (size_t)interpreterProxy->byteSizeOf(buffer) >= s->need * 4
	       && interpreterProxy->isMemberOf(buffer, (char *)"WordArray");
}

static int64_t
scanFinish(int64_t opIndex, int result)
{
	return (int64_t)scanFinishFor(opIndex, result);
}

/* destination: the buffer (argument 6); timed: its elapsed time leaves out
   the image's (DC-31) */
static const cbk_kind_config scanKind = {
	"PCRE2 scan", PC_KIT_STACK, sizeof(ScanOp), 1u << 6, 1, scanDestinationsValid, scanFinish
};
static const cbk_kind_config *const kitKinds[1] = { &scanKind };

/* CBK_KIT_STACK_BEGIN: the code below runs on the operation's stack (R-K2) */

/* A text of a callout (its string or its mark) in the units of the code */
static void
calloutText(cbk_value *v, const void *units, size_t n, int wide, uint32_t mode)
{
	if (units == NULL) {
		v->kind = CBK_NIL;
		return;
	}
	v->kind = wide ? CBK_UCS4 : mode == PC_MODE_UTF8 ? CBK_UTF8 : CBK_LATIN1;
	v->u.s.p = units;
	v->u.s.n = n;
}

static void
intOf(cbk_value *v, int64_t i)
{
	v->kind = CBK_INT;
	v->u.i = i;
}

/* A callout: the request {number. string or nil. position. start of the
   match. capture top. capture last. offsets (an Array of 2 x capture top
   Integers, -1 unset). mark or nil. pattern position. next item length.
   flags}, offsets in code units; the answer clamped to int32 */
static int
scanCallout(void *ctx, const pc_callout *c)
{
	ScanOp *s = ctx;
	cbk_value args[11], answer;
	int64_t local[PC_LOCAL_INTS], *ints = local;
	uint32_t n = 2 * c->captureTop, i;
	int rc;

	if (n > PC_LOCAL_INTS && (ints = pc_scratch((size_t)n * sizeof *ints)) == NULL) {
		return PC_ERROR_CALLOUT;
	}
	for (i = 0; i < n; i++) {
		ints[i] = c->ovector[i] == SIZE_MAX ? -1 : (int64_t)c->ovector[i];
	}
	intOf(&args[0], c->number);
	calloutText(&args[1], c->string, c->stringLength, c->wide, s->mode);
	intOf(&args[2], (int64_t)c->position);
	intOf(&args[3], (int64_t)c->startMatch);
	intOf(&args[4], c->captureTop);
	intOf(&args[5], c->captureLast);
	args[6].kind = CBK_INTS;
	args[6].u.s.p = ints;
	args[6].u.s.n = n;
	calloutText(&args[7], c->mark, c->markLength, c->wide, s->mode);
	intOf(&args[8], (int64_t)c->patternPosition);
	intOf(&args[9], (int64_t)c->nextItemLength);
	intOf(&args[10], c->flags);
	rc = cbk_call(s->op, PC_CALLOUT_TAG, args, 11, CBK_ACCEPT(CBK_INT), &answer);
	if (ints != local) {
		pc_scratch_free(ints);
	}
	if (rc != CBK_OK) {
		return PC_ERROR_CALLOUT;
	}
	return answer.u.i < INT32_MIN ? INT32_MIN : answer.u.i > INT32_MAX ? INT32_MAX : (int)answer.u.i;
}

static int
scanBody(cbk_op *op, void *state)
{
	ScanOp *s = state;
	size_t bytes = s->text.length * s->unitBytes;
	sqInt buffer;

	s->op = op;
	/* the copy and the records count against the transient budget, as the
	   widened and guarded copies of a scan do (agy's review of workflow 5,
	   cbkit A8) */
	if (!pc_scratch_fits(bytes + s->need * sizeof *s->records)) {
		s->copy = s->records = NULL;
		s->budget = 1;
	} else {
		s->copy = pc_scratch(bytes);
		s->records = pc_scratch(s->need * sizeof *s->records);
	}
	if (s->copy == NULL || s->records == NULL) {
		/* PCRE2_ERROR_NOMEMORY, before anything is matched: a header of no
		   records (never the records of an earlier call) is the answer's */
		s->status = -48;
		buffer = cbk_destination(op, 0);
		if (!cbk_aborting(op) && interpreterProxy->isWords(buffer)
		    && (size_t)interpreterProxy->byteSizeOf(buffer) >= PC_HEADER_WORDS * 4) {
			uint32_t *header = interpreterProxy->firstIndexableField(buffer);

			memset(header, 0, PC_HEADER_WORDS * 4);
			header[1] = (uint32_t)s->from;
			header[3] = s->max != 0 ? (uint32_t)((s->need - PC_HEADER_WORDS) / (2 * (size_t)s->max)) : 0;
			header[4] = s->budget ? PC_H_BUDGET : 0;
			s->written = 1;
		}
	} else {
		if (bytes != 0) {
			memcpy(s->copy, s->text.units, bytes);
		}
		s->text.units = s->copy;        /* (the object is not read again) */
		s->status = pc_scan_callouts(s->handle, &s->text, s->from, s->options, s->lim, s->max, s->headerIn,
		                             s->records, s->need, scanCallout, s);
		/* the records into the buffer here, where no block runs before the
		   end (scanDestinationsValid accepted it at the last resume) */
		buffer = cbk_destination(op, 0);
		if (!cbk_aborting(op) && !isMisuse(s->status) && interpreterProxy->isWords(buffer)
		    && (size_t)interpreterProxy->byteSizeOf(buffer) >= s->need * 4) {
			uint64_t image = cbk_image_us(op);

			/* header [7]: the time of the call in PCRE2, the image's left out */
			s->records[7] = s->records[7] > image ? s->records[7] - (uint32_t)(image > UINT32_MAX ? UINT32_MAX : image) : 0;
			memcpy(interpreterProxy->firstIndexableField(buffer), s->records, s->need * 4);
			s->written = 1;
		}
	}
	pc_scratch_free(s->records);
	pc_scratch_free(s->copy);
	s->records = NULL;
	s->copy = NULL;
	return 0;
}

/* CBK_KIT_STACK_END */

/* The end of a scan with callouts (VM stack): its answer */
static sqInt
scanFinishFor(int64_t opIndex, int result)
{
	ScanOp *f = cbk_state(cbk_finished());
	int status = f->status, written = f->written;

	(void)opIndex;
	(void)result;
	if (isMisuse(status)) {
		cbk_release();
		return failEngine(status);
	}
	if (!written) {
		/* the buffer refused at the end: the op keeps its id, the image
		   signals the kit's error */
		cbk_release_refused();
		return fail(PrimErrBadArgument);
	}
	cbk_release();
	sliceOver(status);
	return answerInteger(status);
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

/*	PCRE2Primitives class>>primScan: handle subject: subject from: start
		options: matchOptions limits: limitsWords max: maxMatches into: buffer
		op: anOperation
	<primitive: 'primitiveScanCallouts' module: 'PCRE2Plugin' error: ec>
	primitiveScan's scan (the same arguments, checked in the same order)
	whose callouts ask the image, as an operation of the callback kit
	(anOperation, a CallbackKitOperation, run by its run:; Phase 2 SPEC
	4.5, DC-7): the primitive answers the op while a callout waits for its
	answer (the scan with callouts above).  A primitive of its own (agy's
	review of workflow 5, cbkit A2): primitiveScan, the eager scan, keeps
	its code and its accessor depth 0. */
EXPORT(sqInt)
primitiveScanCallouts(void)
{
	Units subject, limits, buffer;
	uint32_t lim[PC_LIMIT_WORDS], headerIn[PC_HEADER_WORDS], options, pairs;
	sqInt start, max, op;
	size_t from, need;
	int64_t handle;
	pc_text text;
	int width, status, mode;
	ScanOp s;
	int r;

	if (interpreterProxy->methodArgumentCount() != 8) {
		return fail(PrimErrBadNumArgs);
	}
	op = interpreterProxy->stackValue(0);
	if (!handleAt(7, &handle, &width, &pairs)) {
		return 0;
	}
	if (op == interpreterProxy->nilObject()) {
		return fail(PrimErrBadArgument);
	}
	if (cbk_op_id(op) != 0) {
		/* the resend of a live scan: its other arguments are the first
		   send's, kept by the operation (the kit's resume skips even this) */
		memset(&s, 0, sizeof s);
		if ((status = (int)cbk_run(&scanKind, 0, (uint64_t)handle, scanBody, &s, &r)) == CBK_RUN_FAILED) {
			return 0;
		}
		return status == CBK_RUN_PENDING ? cbk_return_pending(0) : scanFinishFor(0, r);
	}
	if (!wordArrayOf(interpreterProxy->stackValue(1), PC_HEADER_WORDS, &buffer)
	    || !sameWordArrayOf(interpreterProxy->stackValue(3), PC_LIMIT_WORDS, &buffer, &limits)
	    || !textUnitsOf(interpreterProxy->stackValue(6), 0, &subject)
	    || buffer.oop == subject.oop || buffer.oop == limits.oop
	    || (width == 8 && subject.words)
	    || op == buffer.oop || op == subject.oop || op == limits.oop) {
		return fail(PrimErrBadArgument);
	}
	if (!smallIntegerAt(5, &start) || !wordAt(4, &options) || !smallIntegerAt(2, &max)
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
	/* a scan with callouts: one operation of the kit */
	memset(&s, 0, sizeof s);
	s.handle = handle;
	s.text = text;
	s.unitBytes = text.wide ? 4 : 1;
	s.from = from;
	s.need = need;
	s.options = options;
	s.max = (uint32_t)max;
	pc_handle_info(handle, &width, &mode, &pairs);
	s.mode = (uint32_t)mode;
	memcpy(s.lim, lim, sizeof lim);
	memcpy(s.headerIn, headerIn, sizeof headerIn);
	if ((status = (int)cbk_run(&scanKind, 0, (uint64_t)handle, scanBody, &s, &r)) == CBK_RUN_FAILED) {
		return 0;
	}
	return status == CBK_RUN_PENDING ? cbk_return_pending(0) : scanFinishFor(0, r);
}

/*	PCRE2Primitives class>>primCalloutEnumerate: handle into: words
	<primitive: 'primitiveCalloutEnumerate' module: 'PCRE2Plugin' error: ec>
	The callouts of the code (pcre2_callout_enumerate; no callback into the
	image), 5 words each in words (a mutable WordArray, exactly): number
	(255 automatic, 0 a string callout), the offset of the string in the
	pattern (16rFFFFFFFF for a numbered callout), its length, the pattern
	position, the next item's length.  Answer how many callouts there are
	(more than words holds: call again with a larger one). */
EXPORT(sqInt)
primitiveCalloutEnumerate(void)
{
	Units words;
	uint32_t pairs;
	int64_t handle;
	size_t count;
	int width, status;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return fail(PrimErrBadNumArgs);
	}
	if (!handleAt(1, &handle, &width, &pairs)) {
		return 0;
	}
	if (!wordArrayOf(interpreterProxy->stackValue(0), 0, &words)) {
		return fail(PrimErrBadArgument);
	}
	if (interpreterProxy->isOopImmutable(words.oop)) {
		return fail(PrimErrNoModification);
	}
	status = pc_callout_enumerate(handle, words.base, words.units / 5, &count);
	if (status != 0) {
		return failEngine(status);
	}
	return answerInteger((int64_t)count);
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
	{(void*)_m, "primitiveCallbackClose\000\000", (void*)primitiveCallbackClose},
	{(void*)_m, "primitiveCallbackInfo\000\000", (void*)primitiveCallbackInfo},
	{(void*)_m, "primitiveCallbackResume\000\002", (void*)primitiveCallbackResume},
	{(void*)_m, "primitiveCalloutEnumerate\000\000", (void*)primitiveCalloutEnumerate},
	{(void*)_m, "primitiveCompile\000\000", (void*)primitiveCompile},
	{(void*)_m, "primitiveErrorMessage\000\000", (void*)primitiveErrorMessage},
	{(void*)_m, "primitiveFree\000\000", (void*)primitiveFree},
	{(void*)_m, "primitiveFreeAll\000\000", (void*)primitiveFreeAll},
	{(void*)_m, "primitiveInfo\000\000", (void*)primitiveInfo},
	{(void*)_m, "primitiveNameTable\000\000", (void*)primitiveNameTable},
	{(void*)_m, "primitiveScan\000\000", (void*)primitiveScan},
	{(void*)_m, "primitiveScanCallouts\000\002", (void*)primitiveScanCallouts},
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

EXPORT(signed char) primitiveCallbackCloseAccessorDepth = 0;
EXPORT(signed char) primitiveCallbackInfoAccessorDepth = 0;
EXPORT(signed char) primitiveCallbackResumeAccessorDepth = 2;
EXPORT(signed char) primitiveCalloutEnumerateAccessorDepth = 0;
EXPORT(signed char) primitiveCompileAccessorDepth = 0;
EXPORT(signed char) primitiveErrorMessageAccessorDepth = 0;
EXPORT(signed char) primitiveFreeAccessorDepth = 0;
EXPORT(signed char) primitiveFreeAllAccessorDepth = 0;
EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitiveNameTableAccessorDepth = 0;
EXPORT(signed char) primitiveScanAccessorDepth = 0;
EXPORT(signed char) primitiveScanCalloutsAccessorDepth = 2;
EXPORT(signed char) primitiveSetBudgetsAccessorDepth = 0;
EXPORT(signed char) primitiveStatisticsAccessorDepth = 0;
EXPORT(signed char) primitiveSubstituteAccessorDepth = 0;
EXPORT(signed char) primitiveUtf8CountAccessorDepth = 0;
EXPORT(signed char) primitiveUtf8SkipAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
