/* SQLitePlugin.c -- the VM side of the SQLitePlugin: the module functions and
 * the 40 primitives of the package SQLite (the Smalltalk repository
 * sqlite.st, class side of SQLitePrimitives: the 34 of the first version,
 * the four registrations of the image's blocks and the callback kit's
 * Close and Info, Phase 2 SPEC 4.5), which call the engine
 * (src/engine/sl*.c: SQLite 3.54.1, single-threaded, with FTS5, R*Tree, the
 * math functions and the session extension) through slEngine.h.  This is
 * the only file of the plugin that includes VM headers, and it never
 * includes sqlite3.h.  docs/SQLite.md, "Primitive contract", gives every
 * primitive with its arguments and answers.
 *
 * Every primitive checks its arguments in the same order and fails, without
 * writing anything, at the first wrong one (SPEC 3.2):
 *   1. the argument count                         PrimErrBadNumArgs
 *   2. a handle: a SmallInteger whose kind is the  PrimErrBadArgument
 *      one the primitive takes, and live           PrimErrNotFound
 *   3. the kinds of the objects (exact classes for PrimErrBadArgument
 *      ByteArray, Array and WordArray arguments,
 *      and for the TEXT a bind takes), one level
 *      down for bind, combine and apply; an object
 *      the primitive writes differs from every
 *      other argument (R8); no 0 unit in SQL or a
 *      name (CS-M14)
 *   4. the integers are SmallIntegers in range,    PrimErrBadArgument
 *      option bits allowed; offsets and counts     PrimErrBadIndex
 *      in range
 *   5. the destinations are mutable                PrimErrNoModification
 *      and large enough                            PrimErrBadArgument
 * Input word arrays (limits, the input slots of a header) are copied into C
 * locals at entry (R9); headers and info words are written only at return.
 * An object of a format the glue does not recognise (a forwarder after
 * becomeForward:, a pointer object where bytes are expected) fails with
 * PrimErrBadArgument, never a status, so that the VM follows forwarders to
 * the accessor depth and runs the primitive again (CS-m4).  The engine
 * checks again what it depends on and answers misuse as SL_E_* codes
 * (<= -1000), mapped below to failures.  Everything else, SQLite's result
 * codes and the plugin's statuses included, is an answer.
 *
 * Allocation and GC: answers are built with instantiateClassindexableSize,
 * which never runs a GC (past eden's threshold Spur allocates in old space),
 * so every oop and every firstIndexableField pointer stays valid during the
 * call; values are stored with storePointerofObjectwithValue.  After every
 * allocation the glue reads failed() (rule R11): instantiate can set a
 * failure code and answer 0, and then the primitive fails with that code;
 * it clears the code with primitiveFailFor(0) only when the engine then
 * answers a status instead (step's NEED_GC, apply's conflict log).  An
 * allocation that answers 0 without a code fails with PrimErrNoMemory.  The
 * VM runs a primitive that failed with PrimErrNoMemory again after a
 * scavenge and after a full GC (R12): every primitive is safe to run again
 * after it failed (a fetch keeps its row pending; decode, serialize and the
 * changeset primitives are stateless).  C buffers (UTF-8 copies of names and
 * SQL, the oops of one row, a changegroup's inputs) come from the engine's
 * sl_alloc (SQLite's allocator, counted by the hard heap limit) and are
 * freed before the primitive returns: the C side never keeps an oop or a
 * pointer into object memory after a call.
 *
 * Text (SPEC 3.11): TEXT values become ByteStrings when every code point is
 * at most 0xFF, else instances of the class of the wideProto argument (the
 * proxy has no classWideString), with U+FFFD for each invalid byte.  The
 * primitives without a wideProto argument (statement info, last error,
 * connection info, apply's conflict log) answer such text as a ByteArray of
 * its UTF-8 bytes, which the image decodes.
 *
 * Natively it is the shared library libSQLitePlugin.so (.dylib, .dll), whose
 * module functions, primitives and primitiveXAccessorDepth variables the VM
 * finds with dlsym: this target keeps the default visibility, while SQLite
 * (a hidden static library) and the engine (SL_API) export nothing.  In the
 * Emscripten VM it is a builtin plugin (SQUEAK_BUILTIN_PLUGIN): every function
 * is static and the VM finds them through SQLitePlugin_exports, whose rows
 * cmake/emscripten/genPrimitiveTable.cmake parses line by line (keep the
 * layout: a tab, then {(void*)_m, "name\000\ddd", (void*)fn}, where \ddd is
 * the accessor depth: 1 for bind, combine and apply, 2 for prepare and step,
 * whose op argument the VM follows two levels down, 0 for the others).
 */

#include <stdint.h>
#include <string.h>
#include <time.h>

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */

#include "slEngine.h"
#include "cbkGlue.h"			/* the callback kit (plugins/CallbackKit) */

#if defined(__EMSCRIPTEN__)
# include <emscripten.h>
#endif

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

/* Handles are SmallIntegers above 2^56: a 64-bit VM only (cmake refuses the
   plugin on 32-bit targets).  A C99 static assertion: */
typedef char sl_sqInt_must_have_64_bits[sizeof(sqInt) == 8 ? 1 : -1];

/* static in both modes: the VM itself defines a global interpreterProxy */
static struct VirtualMachine *interpreterProxy;
static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"SQLitePlugin (i)";
#else
	"SQLitePlugin (e)";
#endif

EXPORT(const char*) getModuleName(void);
EXPORT(sqInt) initialiseModule(void);
EXPORT(sqInt) primitiveBackupInit(void);
EXPORT(sqInt) primitiveBackupStep(void);
EXPORT(sqInt) primitiveBind(void);
EXPORT(sqInt) primitiveBlobInfo(void);
EXPORT(sqInt) primitiveBlobOpen(void);
EXPORT(sqInt) primitiveBlobRead(void);
EXPORT(sqInt) primitiveBlobWrite(void);
EXPORT(sqInt) primitiveCallbackClose(void);
EXPORT(sqInt) primitiveCallbackInfo(void);
EXPORT(sqInt) primitiveCallbackResume(void);
EXPORT(sqInt) primitiveChangesetApply(void);
EXPORT(sqInt) primitiveChangesetCombine(void);
EXPORT(sqInt) primitiveChangesetDecode(void);
EXPORT(sqInt) primitiveChangesetInvert(void);
EXPORT(sqInt) primitiveConnectionInfo(void);
EXPORT(sqInt) primitiveCreateCollation(void);
EXPORT(sqInt) primitiveCreateFunction(void);
EXPORT(sqInt) primitiveDbConfig(void);
EXPORT(sqInt) primitiveDeserialize(void);
EXPORT(sqInt) primitiveErrorString(void);
EXPORT(sqInt) primitiveInfo(void);
EXPORT(sqInt) primitiveLastError(void);
EXPORT(sqInt) primitiveOpen(void);
EXPORT(sqInt) primitivePrepare(void);
EXPORT(sqInt) primitiveRelease(void);
EXPORT(sqInt) primitiveReleaseAll(void);
EXPORT(sqInt) primitiveReset(void);
EXPORT(sqInt) primitiveSerialize(void);
EXPORT(sqInt) primitiveSessionAttach(void);
EXPORT(sqInt) primitiveSessionChangeset(void);
EXPORT(sqInt) primitiveSessionConfig(void);
EXPORT(sqInt) primitiveSessionCreate(void);
EXPORT(sqInt) primitiveSetAuthorizer(void);
EXPORT(sqInt) primitiveSetHeapLimit(void);
EXPORT(sqInt) primitiveSetLimit(void);
EXPORT(sqInt) primitiveSetProgress(void);
EXPORT(sqInt) primitiveStatementInfo(void);
EXPORT(sqInt) primitiveStatistics(void);
EXPORT(sqInt) primitiveStep(void);
EXPORT(sqInt) primitiveUtf8Count(void);
EXPORT(sqInt) primitiveUtf8Encode(void);
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter);
EXPORT(sqInt) shutdownModule(void);


/*** The module ***/

/* A seed that differs between loads and sessions: the session ID mixed with
 * the clocks and two addresses, through splitmix64's finalizer (as
 * PCRE2Plugin's).  The engine draws its handle nonce and the first
 * generations of its slots from it. */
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

/* The host of the build (SPEC 3.13): its file system, not the JavaScript
 * engine that runs it (pharo-web.wasm runs under node in the lanes too).
 * packaging/emscripten/node/node-pre.js, the --pre-js of the NODERAWFS VM
 * only, sets Module['pharoNodeRawFS']: node (no fsync, no locks between
 * processes); without it, web (MEMFS, saved with the image).  EM_ASM cannot
 * be compiled in a function that calls setjmp: this one does not.  Nor
 * under -std=c99 (emscripten/em_asm.h stops with "EM_ASM does not work in
 * -std=c* modes"): cmake/plugins.cmake's C_STANDARD 99 keeps the GNU
 * extensions (-std=gnu99), and test lanes that compile this file for
 * Emscripten must too. */
#if defined(__EMSCRIPTEN__)
static int __attribute__((noinline))
hostOfBuild(void)
{
	return EM_ASM_INT({ return Module['pharoNodeRawFS'] ? 1 : 0; }) ? SL_HOST_NODE : SL_HOST_WEB;
}
#else
static int
hostOfBuild(void)
{
	return SL_HOST_NATIVE;
}
#endif

EXPORT(const char*)
getModuleName(void)
{
	return moduleName;
}

/* sqlite3_initialize, the hard heap limit, the host: once per load.  A
   module whose SQLite cannot initialise does not load (its primitives then
   fail, and the image says the plugin is unavailable). */
static const cbk_kind_config *const kitKinds[2];   /* the kit's kinds of this plugin: step, prepare */

EXPORT(sqInt)
initialiseModule(void)
{
	cbk_declare_kinds(kitKinds, 2);
	return sl_init(loadSeed(), hostOfBuild()) == 0;
}

/* Only at Smalltalk unloadModule: (never at exit): refused (0) while a kit
   operation is live, whose stack runs this plugin's code (SPEC 4.2); else
   every connection is closed with its cascade, then sqlite3_shutdown */
EXPORT(sqInt)
shutdownModule(void)
{
	if (!cbk_shutdown()) {
		return 0;
	}
	sl_shutdown();
	return 1;
}

/* The kit picks its backend here (the coroutine natively, none on
   Emscripten); the plugin loads without one too */
EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
	    && interpreterProxy->minorVersion() >= VM_PROXY_MINOR
	    && cbk_init(interpreterProxy);
}

/* primCallbackClose: anOp and primCallbackInfo, the kit's (SPEC 4.2) */
CBK_PRIMITIVES


/*** Failures ***/

#define SMALLINTEGER_MAX ((((sqInt)1) << 60) - 1)
#define SMALLINTEGER_MIN (-(((sqInt)1) << 60))
#define NONE_OFFSET 0xFFFFFFFFu      /* an info word: no error offset */

static sqInt
fail(sqInt code)
{
	return interpreterProxy->primitiveFailFor(code);
}

/* After an allocation that answered 0: the code instantiate set (R11), else
   PrimErrNoMemory */
static sqInt
failAllocation(void)
{
	return interpreterProxy->failed() ? 0 : fail(PrimErrNoMemory);
}

/* The failure of an SL_E_* code of the engine (SPEC 3.2) */
static sqInt
failEngine(int64_t code)
{
	switch (code) {
	case SL_E_NOTFOUND: return fail(PrimErrNotFound);
	case SL_E_RANGE: return fail(PrimErrBadIndex);
	case SL_E_NOMEM: return failAllocation();
	case SL_E_BUSY: return fail(PrimErrInappropriate);
	case SL_E_KIND:
	case SL_E_OPTION:
	case SL_E_BUFFER:
	case SL_E_ALIAS: return fail(PrimErrBadArgument);
	default: return fail(PrimErrGenericFailure);
	}
}

/* Whether an engine answer is misuse (an SL_E_* code) */
static int
isMisuse(int64_t answer)
{
	return answer <= SL_E_NOTFOUND && answer >= SL_E_BUSY;
}

/* WebAssembly has no heartbeat thread: the interpreter reads the clock only
 * every 2000 polls (src/common/heartbeat.c), so after a long call the timer
 * and the end of the host's slice would wait until the image has made that
 * many sends and jumps.  After every primitive that ran SQLite code, whatever
 * it answers (PCRE2 glue-1), the next poll reads the clock, as the heartbeat
 * thread would have beaten during the call natively: a Delay that came due
 * wakes its process, and the VM returns to the host when its slice is over.
 * Natively nothing. */
static void
sliceOver(void)
{
#if defined(__EMSCRIPTEN__)
	ioHeartbeatPollCountdown = 0;
#endif
}


/*** Arguments ***/

/* Argument i (0-based, the first argument first) */
static sqInt
arg(int i)
{
	return interpreterProxy->stackValue(interpreterProxy->methodArgumentCount() - 1 - i);
}

static int
argCount(int n)
{
	if (interpreterProxy->methodArgumentCount() != n) {
		fail(PrimErrBadNumArgs);
		return 0;
	}
	return 1;
}

/* n arguments, or n + 1 whose last is the kit's operation (or nil): the
   callback-capable primitives (DC-7), which today's sqlite.st sends
   without it */
static int
argCountOrOp(int n)
{
	sqInt m = interpreterProxy->methodArgumentCount();

	if (m != n && m != n + 1) {
		fail(PrimErrBadNumArgs);
		return 0;
	}
	return 1;
}

/* The operation argument of a callback-capable primitive with n arguments
   without it: nil when it was not given */
static sqInt
opArgument(int n)
{
	return interpreterProxy->methodArgumentCount() == n + 1 ? arg(n) : interpreterProxy->nilObject();
}

/* The SmallInteger argument i into *value, or 0 */
static int
smallIntegerAt(int i, sqInt *value)
{
	sqInt oop = arg(i);

	if (!interpreterProxy->isIntegerObject(oop)) {
		return 0;
	}
	*value = interpreterProxy->integerValueOf(oop);
	return 1;
}

/* A SmallInteger argument in lo .. hi, or 0 */
static int
rangeAt(int i, sqInt lo, sqInt hi, sqInt *value)
{
	return smallIntegerAt(i, value) && *value >= lo && *value <= hi;
}

/* true or false into *value, or 0 */
static int
booleanAt(int i, int *value)
{
	sqInt oop = arg(i);

	if (oop == interpreterProxy->trueObject()) {
		*value = 1;
		return 1;
	}
	if (oop == interpreterProxy->falseObject()) {
		*value = 0;
		return 1;
	}
	return 0;
}

/* Step 2: argument i is a live handle of kind, into *h; else the failure
   is set (a non-SmallInteger or another kind: PrimErrBadArgument; stale,
   freed, forged: PrimErrNotFound) */
static int
handleAt(int i, int kind, int64_t *h)
{
	sqInt v;

	if (!smallIntegerAt(i, &v)) {
		fail(PrimErrBadArgument);
		return 0;
	}
	*h = (int64_t)v;
	switch (sl_check(*h, kind)) {
	case 0: return 1;
	case SL_E_NOTFOUND: fail(PrimErrNotFound); return 0;
	default: fail(PrimErrBadArgument); return 0;
	}
}

/* An Integer (a SmallInteger, or a LargePositiveInteger or
   LargeNegativeInteger of any size) into *value: 1, 0 when oop is no
   Integer, -1 when it is outside int64 */
static int
int64Of(sqInt oop, int64_t *value)
{
	sqInt cls;
	const uint8_t *p;
	uint64_t magnitude = 0;
	size_t n, k;

	if (interpreterProxy->isIntegerObject(oop)) {
		*value = (int64_t)interpreterProxy->integerValueOf(oop);
		return 1;
	}
	if (!interpreterProxy->isBytes(oop)) {
		return 0;
	}
	cls = interpreterProxy->fetchClassOf(oop);
	if (cls != interpreterProxy->classLargePositiveInteger() && cls != interpreterProxy->classLargeNegativeInteger()) {
		return 0;
	}
	n = (size_t)interpreterProxy->byteSizeOf(oop);
	p = interpreterProxy->firstIndexableField(oop);
	if (n != 0 && p == NULL) {
		return 0;
	}
	for (k = 0; k < n; k++) {
		if (k >= 8) {
			if (p[k] != 0) {
				return -1;
			}
		} else {
			magnitude |= (uint64_t)p[k] << (8 * k);
		}
	}
	if (cls == interpreterProxy->classLargePositiveInteger()) {
		if (magnitude > (uint64_t)INT64_MAX) {
			return -1;
		}
		*value = (int64_t)magnitude;
	} else {
		if (magnitude > (uint64_t)INT64_MAX + 1) {
			return -1;
		}
		*value = magnitude == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)magnitude;
	}
	return 1;
}

/* The units of a bytes or words object, read in place (PCRE2Plugin's
   unitsOf): words is 1 for 32-bit units.  A CompiledMethod is a bytes
   object whose firstIndexableField is NULL: refused (unless empty, which
   it never is). */
typedef struct {
	sqInt oop;
	void *base;
	size_t units;
	int words;
} Units;

static int
unitsOf(sqInt oop, int bytesTaken, int wordsTaken, Units *u)
{
	u->oop = oop;
	u->base = NULL;
	u->units = 0;
	u->words = 0;
	if (interpreterProxy->isIntegerObject(oop)) {
		return 0;
	}
	if (interpreterProxy->isBytes(oop)) {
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

/* A word array, input or output: a WordArray exactly (glue-2).  The proxy
   has no classWordArray, so the class is checked by its name
   (isMemberOf: the exact class, no subclass); any other words object (a
   BoxedFloat64, a WideSymbol, a Bitmap, a WideString) is refused, since the
   glue would overwrite it. */
static int
wordsAt(int i, Units *u)
{
	return unitsOf(arg(i), 0, 1, u) && interpreterProxy->isMemberOf(arg(i), (char *)"WordArray");
}

/* A ByteArray exactly (PCRE2 glue-2) */
static int
byteArrayOf(sqInt oop, Units *u)
{
	return unitsOf(oop, 1, 0, u) && interpreterProxy->fetchClassOf(oop) == interpreterProxy->classByteArray();
}

/* An Array exactly */
static int
isArray(sqInt oop)
{
	return !interpreterProxy->isIntegerObject(oop) && interpreterProxy->fetchClassOf(oop) == interpreterProxy->classArray();
}

/* Text for SQL, a name, a path or a string to encode: a ByteArray (UTF-8 as
   it is), another bytes object (Latin-1: ByteString, ByteSymbol), or a words
   object (code points: WideString, WideSymbol); never a LargeInteger nor a
   BoxedFloat64.  enc is the SL_ENC_* of the engine; zero is set when a 0
   unit is in it (refused: CS-M14); ascii when every unit is below 0x80. */
typedef struct {
	Units u;
	int enc;
	int isByteArray;
	int zero;
	int ascii;
} Text;

static int
textOf(sqInt oop, Text *t)
{
	sqInt cls;
	size_t k;

	memset(t, 0, sizeof *t);
	if (!unitsOf(oop, 1, 1, &t->u)) {
		return 0;
	}
	cls = interpreterProxy->fetchClassOf(oop);
	if (cls == interpreterProxy->classLargePositiveInteger() || cls == interpreterProxy->classLargeNegativeInteger()
	    || cls == interpreterProxy->classFloat()) {
		return 0;
	}
	t->isByteArray = cls == interpreterProxy->classByteArray();
	t->enc = t->u.words ? SL_ENC_UTF32 : t->isByteArray ? SL_ENC_UTF8 : SL_ENC_LATIN1;
	t->ascii = 1;
	if (t->u.words) {
		const uint32_t *w = t->u.base;

		for (k = 0; k < t->u.units; k++) {
			if (w[k] == 0) {
				t->zero = 1;
			}
			if (w[k] >= 0x80) {
				t->ascii = 0;
			}
		}
	} else {
		const uint8_t *b = t->u.base;

		for (k = 0; k < t->u.units; k++) {
			if (b[k] == 0) {
				t->zero = 1;
			}
			if (b[k] >= 0x80) {
				t->ascii = 0;
			}
		}
	}
	return 1;
}

/* Argument i as a name, path or SQL text without a 0 unit */
static int
nameAt(int i, Text *t)
{
	return textOf(arg(i), t) && !t->zero;
}

/* nil (t->u.oop is nil then) or a name */
static int
nameOrNilAt(int i, Text *t)
{
	if (arg(i) == interpreterProxy->nilObject()) {
		memset(t, 0, sizeof *t);
		t->u.oop = arg(i);
		return 1;
	}
	return nameAt(i, t);
}

/* A NUL-terminated UTF-8 copy of the text (sl_free it): 0, or the engine's
   answer: SL_BAD_VALUE (a surrogate or a value above 0x10FFFF in a
   WideString), SQLITE_NOMEM (7) */
static int
cstringOf(const Text *t, char **out)
{
	uint8_t *buffer = NULL;
	size_t bytes = 0;
	int rc = sl_text_utf8(t->u.base, t->u.units, t->enc, &buffer, &bytes);

	*out = (char *)buffer;
	return rc;
}

/* A words object of at least min units, mutable, written at return */
static sqInt
checkDestination(const Units *u, size_t min)
{
	if (interpreterProxy->isOopImmutable(u->oop)) {
		return fail(PrimErrNoModification);
	}
	if (u->units < min) {
		return fail(PrimErrBadArgument);
	}
	return 0;
}

/* The class of TEXT with code points above 0xFF (SPEC 3.10.6): a words
   object of size 0 that is neither a BoxedFloat64 nor a ByteString (CS-M4:
   instantiate of classFloat with a size other than 2 fails, and a
   WideSymbol is never empty) */
static int
wideProtoOf(sqInt oop, sqInt *cls)
{
	Units u;

	if (!unitsOf(oop, 0, 1, &u) || u.units != 0) {
		return 0;
	}
	*cls = interpreterProxy->fetchClassOf(oop);
	return *cls != interpreterProxy->classFloat() && *cls != interpreterProxy->classString();
}

static int
wideProtoAt(int i, sqInt *cls)
{
	return wideProtoOf(arg(i), cls);
}

static uint32_t
saturated32(uint64_t v)
{
	return v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;
}


/*** Answers ***/

/* A new instance of cls with size slots or units, or 0 (then failAllocation) */
static sqInt
instantiate(sqInt cls, size_t size)
{
	sqInt oop = interpreterProxy->instantiateClassindexableSize(cls, (sqInt)size);

	return interpreterProxy->failed() ? 0 : oop;
}

static sqInt
bytesObject(sqInt cls, const void *p, size_t n)
{
	sqInt oop = instantiate(cls, n);

	if (oop && n) {
		memcpy(interpreterProxy->firstIndexableField(oop), p, n);
	}
	return oop;
}

/* A new ByteString holding the C string s (ASCII: versions, VFS names,
   sqlite3_errstr), or 0 */
static sqInt
stringObject(const char *s)
{
	return bytesObject(interpreterProxy->classString(), s, s ? strlen(s) : 0);
}

static void
put(sqInt array, sqInt index0, sqInt value)
{
	interpreterProxy->storePointerofObjectwithValue(index0, array, value);
}

static sqInt
booleanObject(int value)
{
	return value ? interpreterProxy->trueObject() : interpreterProxy->falseObject();
}

/* value as a SmallInteger, saturated at the SmallInteger range (counters,
   sizes) */
static void
putInteger(sqInt array, sqInt index0, int64_t value)
{
	put(array, index0, interpreterProxy->integerObjectOf(value > SMALLINTEGER_MAX ? SMALLINTEGER_MAX
		: value < SMALLINTEGER_MIN ? SMALLINTEGER_MIN : (sqInt)value));
}

/* A new Array of n SmallIntegers, or 0 */
static sqInt
integerArray(const int64_t *values, int n)
{
	sqInt array = instantiate(interpreterProxy->classArray(), (size_t)n);
	int i;

	if (array) {
		for (i = 0; i < n; i++) {
			putInteger(array, i, values[i]);
		}
	}
	return array;
}

/* An Integer of int64 (SPEC 3.11): a SmallInteger, else a LargePositive- or
   LargeNegativeInteger of 8 bytes, the magnitude little-endian (never
   signed64BitIntegerFor: eden-only), or 0 */
static sqInt
integerObject(int64_t v)
{
	uint64_t magnitude;
	uint8_t *p;
	sqInt oop;
	int k;

	if (v >= SMALLINTEGER_MIN && v <= SMALLINTEGER_MAX) {
		return interpreterProxy->integerObjectOf((sqInt)v);
	}
	magnitude = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
	oop = instantiate(v < 0 ? interpreterProxy->classLargeNegativeInteger()
	                        : interpreterProxy->classLargePositiveInteger(), 8);
	if (oop) {
		p = interpreterProxy->firstIndexableField(oop);
		for (k = 0; k < 8; k++) {
			p[k] = (uint8_t)(magnitude >> (8 * k));
		}
	}
	return oop;
}

/* The VM's own test (cointerp.c isSmallFloatValue, copied verbatim with
   its three cases, CS-m2): the exponent field 897..1151; or 0 with a zero
   mantissa (+-0.0); or 896 with a non-zero mantissa */
static int
isSmallFloatValue(double d)
{
	uint64_t raw = 0, exponent;

	memcpy(&raw, &d, sizeof raw);
	exponent = (raw >> 52) & 0x7FF;
	return exponent > 896
		? exponent <= 0xFF + 896
		: (raw & ((UINT64_C(1) << 52) - 1)) == 0
			? exponent == 0
			: exponent == 896;
}

/* A BoxedFloat64: two 32-bit words (instantiate of classFloat with another
   size fails, CS-M4) holding the 8 bytes in native order, or 0 */
static sqInt
boxedFloat(double d)
{
	sqInt oop = instantiate(interpreterProxy->classFloat(), 2);

	if (oop) {
		memcpy(interpreterProxy->firstIndexableField(oop), &d, sizeof d);
	}
	return oop;
}

/* A Float: an immediate SmallFloat64 when the VM has one for d (floatObjectOf
   allocates otherwise, in eden only), else a BoxedFloat64; or 0 */
static sqInt
floatObject(double d)
{
	return isSmallFloatValue(d) ? interpreterProxy->floatObjectOf(d) : boxedFloat(d);
}

/* TEXT of SQLite (SPEC 3.11) by the class sl_utf8_scan gives it:
   SL_UTF8_ASCII and SL_UTF8_LATIN1 a ByteString of chars characters; the
   others an instance of wideClass of chars code points (U+FFFD for each
   invalid byte), or with wideClass 0 a ByteArray of the bytes; textClass
   -1 (raw mode) a ByteArray of the bytes.  0 when an allocation failed. */
static sqInt
decodedText(const uint8_t *p, size_t n, int textClass, size_t chars, sqInt wideClass)
{
	sqInt oop;

	switch (textClass) {
	case SL_UTF8_ASCII:
		return bytesObject(interpreterProxy->classString(), p, n);
	case SL_UTF8_LATIN1:
		if ((oop = instantiate(interpreterProxy->classString(), chars))) {
			sl_utf8_decode_latin1(p, n, interpreterProxy->firstIndexableField(oop));
		}
		return oop;
	case SL_UTF8_WIDE:
	case SL_UTF8_INVALID:
		if (!wideClass) {
			return bytesObject(interpreterProxy->classByteArray(), p, n);
		}
		if ((oop = instantiate(wideClass, chars))) {
			sl_utf8_decode_wide(p, n, interpreterProxy->firstIndexableField(oop));
		}
		return oop;
	default:
		return bytesObject(interpreterProxy->classByteArray(), p, n);
	}
}

/* UTF-8 from SQLite (a name, a message, SQL) as decodedText answers it */
static sqInt
textObject(const char *s, size_t n, sqInt wideClass)
{
	sl_utf8_scan_t scan;
	int cls = sl_utf8_scan((const uint8_t *)s, n, &scan);

	return decodedText((const uint8_t *)s, n, cls, scan.chars, wideClass);
}

/* A value of a row or a changeset (SPEC 3.11), or 0 */
static sqInt
valueObject(const sl_value *v, sqInt wideClass)
{
	switch (v->type) {
	case SL_INTEGER: return integerObject(v->i);
	case SL_FLOAT: return floatObject(v->d);
	case SL_TEXT: return decodedText(v->p, v->n, v->textClass, v->chars, wideClass);
	case SL_BLOB: return bytesObject(interpreterProxy->classByteArray(), v->p, v->n);
	default: return interpreterProxy->nilObject();
	}
}

static sqInt
answer(sqInt oop)
{
	return interpreterProxy->methodReturnValue(oop);
}

/* A status, a code or a handle: all SmallIntegers */
static sqInt
answerInteger(int64_t value)
{
	return answer(interpreterProxy->integerObjectOf((sqInt)value));
}

/* A new ByteArray of the engine's bytes (given back to it in every case), or
   the failure; a retry runs the engine again (R12: stateless) */
static sqInt
answerBytes(sl_bytes *b)
{
	sqInt oop = bytesObject(interpreterProxy->classByteArray(), b->p, b->n);

	sl_bytes_free(b);
	return oop ? answer(oop) : failAllocation();
}


/*** The module's information ***/

/*	SQLitePrimitives class>>primInfo
	<primitive: 'primitiveInfo' module: 'SQLitePlugin' error: ec>
	Answer an Array of 20 (SPEC 3.10.1): { protocol. 'SQLitePlugin 1.0'.
	sqlite3_libversion(). sqlite3_sourceid(). 'native' or 'emscripten'. host
	('native', 'node' or 'web'). persistence ('durable', 'noFsync' or
	'onImageSave'). sqlite3_threadsafe(). the compile options (an Array of
	Strings). progress period. default rows per batch. maximum rows per batch.
	default byte cap per batch. default time slice (ms). hard heap limit cap.
	current hard heap limit. limit caps (an Array of 14, by the plugin's limit
	index). limits set at open (an Array of 14). maximum handles. default VFS
	name }. */
EXPORT(sqInt)
primitiveInfo(void)
{
	sl_info_t info;
	const char *strings[7];
	sqInt result, options, caps, atOpen, oops[7];
	int i;

	if (!argCount(0)) {
		return 0;
	}
	sl_info(&info);
	strings[0] = info.pluginVersion;
	strings[1] = info.sqliteVersion;
	strings[2] = info.sourceId;
	strings[3] = info.platform;
	strings[4] = info.host;
	strings[5] = info.persistence;
	strings[6] = info.defaultVfs;
	if (!(result = instantiate(interpreterProxy->classArray(), SL_INFO_SLOTS))
	 || !(options = instantiate(interpreterProxy->classArray(), (size_t)info.compileOptions))
	 || !(caps = integerArray(info.limitCaps, SL_LIMIT_COUNT))
	 || !(atOpen = integerArray(info.limitsAtOpen, SL_LIMIT_COUNT))) {
		return failAllocation();
	}
	for (i = 0; i < 7; i++) {
		if (!(oops[i] = stringObject(strings[i]))) {
			return failAllocation();
		}
	}
	for (i = 0; i < info.compileOptions; i++) {
		sqInt option = stringObject(sl_compile_option(i));

		if (!option) {
			return failAllocation();
		}
		put(options, i, option);
	}
	putInteger(result, 0, info.protocol);
	put(result, 1, oops[0]);
	put(result, 2, oops[1]);
	put(result, 3, oops[2]);
	put(result, 4, oops[3]);
	put(result, 5, oops[4]);
	put(result, 6, oops[5]);
	putInteger(result, 7, info.threadsafe);
	put(result, 8, options);
	putInteger(result, 9, info.progressPeriod);
	putInteger(result, 10, info.defaultRows);
	putInteger(result, 11, info.maxRows);
	putInteger(result, 12, (int64_t)info.defaultByteCap);
	putInteger(result, 13, info.timeSliceMs);
	putInteger(result, 14, info.heapCap);
	putInteger(result, 15, info.heapLimit);
	put(result, 16, caps);
	put(result, 17, atOpen);
	putInteger(result, 18, (int64_t)info.maxHandles);
	put(result, 19, oops[6]);
	return answer(result);
}

/*	SQLitePrimitives class>>primStatistics
	<primitive: 'primitiveStatistics' module: 'SQLitePlugin' error: ec>
	Answer an Array of 22 SmallIntegers (saturated; SPEC 3.10.2): live
	connections, statements, blobs, backups, sessions; opens, open failures;
	prepares; fetch calls; rows delivered; batches ended by the slice;
	TIMEOUT answers; BUSY answers; NEED_GC answers; PrimErrNoMemory
	failures; invalid UTF-8 bytes replaced; stale lookups; children closed
	by a cascade; close fallbacks; plugin bugs; sqlite3_memory_used;
	sqlite3_memory_highwater. */
EXPORT(sqInt)
primitiveStatistics(void)
{
	uint64_t stats[SL_STAT_SLOTS];
	sqInt result;
	int i;

	if (!argCount(0)) {
		return 0;
	}
	sl_stats(stats);
	if (!(result = instantiate(interpreterProxy->classArray(), SL_STAT_SLOTS))) {
		return failAllocation();
	}
	for (i = 0; i < SL_STAT_SLOTS; i++) {
		putInteger(result, i, stats[i] > (uint64_t)SMALLINTEGER_MAX ? SMALLINTEGER_MAX : (int64_t)stats[i]);
	}
	return answer(result);
}


/*** Connections ***/

/*	SQLitePrimitives class>>primOpen: path flags: flags vfs: vfsOrNil
	<primitive: 'primitiveOpen' module: 'SQLitePlugin' error: ec>
	path: bytes (':memory:', a file name, or a file: URI with the URI flag),
	without a 0 unit.  flags: bit0 read-only (else read-write), bit1 create,
	bit2 URI, bit3 memory, bit4 no-follow (read-only with create, or another
	bit: PrimErrBadArgument).  vfsOrNil: nil or a VFS name of SPEC 3.6.
	Answer a connection handle, SQLite's code of a failed open, -3
	TABLE_FULL, -4 BAD_VALUE (a URI chose a refused VFS or nolock=1, or the
	path holds a surrogate), or 7 (no memory for the C copy). */
EXPORT(sqInt)
primitiveOpen(void)
{
	Text path, vfs;
	sqInt flags;
	char *cpath = NULL, *cvfs = NULL;
	int64_t result;
	int rc;

	if (!argCount(3)) {
		return 0;
	}
	if (!nameAt(0, &path) || !nameOrNilAt(2, &vfs)) {
		return fail(PrimErrBadArgument);
	}
	if (!smallIntegerAt(1, &flags) || flags < 0 || (flags & ~(sqInt)SL_OPEN_ALL) != 0
	    || ((flags & SL_OPEN_READONLY) && (flags & SL_OPEN_CREATE))) {
		return fail(PrimErrBadArgument);
	}
	if (vfs.u.oop != interpreterProxy->nilObject()) {
		if ((rc = cstringOf(&vfs, &cvfs)) != 0) {
			sl_free(cvfs);
			return rc == SL_SQLITE_NOMEM ? answerInteger(rc) : fail(PrimErrBadArgument);
		}
		if (!sl_vfs_allowed(cvfs, strlen(cvfs))) {
			sl_free(cvfs);
			return fail(PrimErrBadArgument);
		}
	}
	if ((rc = cstringOf(&path, &cpath)) != 0) {
		sl_free(cvfs);
		return answerInteger(rc);
	}
	result = sl_open(cpath, (uint32_t)flags, cvfs);
	sl_free(cpath);
	sl_free(cvfs);
	sliceOver();
	return isMisuse(result) ? failEngine(result) : answerInteger(result);
}

/*	SQLitePrimitives class>>primRelease: handle
	<primitive: 'primitiveRelease' module: 'SQLitePlugin' error: ec>
	Release a handle of any kind: true when a live object was released (a
	connection with the close cascade of SPEC 3.5; a statement finalized; a
	blob closed; a backup finished; a session deleted), false otherwise
	(stale, freed, forged).  Never a failure for a SmallInteger. */
EXPORT(sqInt)
primitiveRelease(void)
{
	sqInt h;
	int released;

	if (!argCount(1)) {
		return 0;
	}
	if (!smallIntegerAt(0, &h)) {
		return fail(PrimErrBadArgument);
	}
	released = sl_release((int64_t)h);
	sliceOver();
	if (released == SL_E_BUSY) {
		return fail(PrimErrInappropriate);   /* R-K6: a kit operation uses it */
	}
	return answer(booleanObject(released));
}

/*	SQLitePrimitives class>>primReleaseAll
	<primitive: 'primitiveReleaseAll' module: 'SQLitePlugin' error: ec>
	Close every connection (each with its cascade); every handle becomes
	stale (a new nonce).  Answer the number of connections closed. */
EXPORT(sqInt)
primitiveReleaseAll(void)
{
	int closed;

	if (!argCount(0)) {
		return 0;
	}
	closed = sl_release_all();
	sliceOver();
	if (closed == SL_E_BUSY) {
		return fail(PrimErrInappropriate);   /* R-K6: a kit operation is live */
	}
	return answerInteger(closed);
}

/*	SQLitePrimitives class>>primLastError: db
	<primitive: 'primitiveLastError' module: 'SQLitePlugin' error: ec>
	Answer an Array of 4: sqlite3_errcode, sqlite3_extended_errcode,
	sqlite3_errmsg (a String, or a ByteArray of UTF-8 when not Latin-1),
	sqlite3_error_offset (bytes, -1 none). */
EXPORT(sqInt)
primitiveLastError(void)
{
	int64_t db;
	sl_error_t e;
	sqInt result, message;
	int rc;

	if (!argCount(1) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if ((rc = sl_last_error(db, &e)) != 0) {
		return failEngine(rc);
	}
	if (!(result = instantiate(interpreterProxy->classArray(), 4))
	    || !(message = textObject(e.message ? e.message : "", e.message ? e.messageBytes : 0, 0))) {
		return failAllocation();
	}
	putInteger(result, 0, e.code);
	putInteger(result, 1, e.extendedCode);
	put(result, 2, message);
	putInteger(result, 3, e.offset);
	return answer(result);
}

/*	SQLitePrimitives class>>primErrorString: code
	<primitive: 'primitiveErrorString' module: 'SQLitePlugin' error: ec>
	Answer sqlite3_errstr(code) as a String; code is a SmallInteger in
	INT_MIN .. INT_MAX (else PrimErrBadArgument, CS-m13). */
EXPORT(sqInt)
primitiveErrorString(void)
{
	sqInt code, result;
	const char *s;

	if (!argCount(1)) {
		return 0;
	}
	if (!rangeAt(0, INT32_MIN, INT32_MAX, &code) || (s = sl_errstr((int64_t)code)) == NULL) {
		return fail(PrimErrBadArgument);
	}
	if (!(result = stringObject(s))) {
		return failAllocation();
	}
	return answer(result);
}

/*	SQLitePrimitives class>>primConnectionInfo: db
	<primitive: 'primitiveConnectionInfo' module: 'SQLitePlugin' error: ec>
	Answer an Array of 12: changes64, total_changes64, last_insert_rowid
	(Integers), autocommit (a Boolean), sqlite3_txn_state (0..2),
	sqlite3_db_readonly of main (-1, 0, 1), the file name of main (a String,
	'' for memory; a ByteArray of UTF-8 when not Latin-1), the page cache
	bytes (SQLITE_DBSTATUS_CACHE_USED), the live statements, blobs, backups
	and sessions of the connection. */
EXPORT(sqInt)
primitiveConnectionInfo(void)
{
	int64_t db;
	sl_conn_info_t ci;
	sqInt result, ints[3], name;
	int rc, k;

	if (!argCount(1) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if ((rc = sl_connection_info(db, &ci)) != 0) {
		return failEngine(rc);
	}
	if (!(result = instantiate(interpreterProxy->classArray(), 12))
	    || !(ints[0] = integerObject(ci.changes))
	    || !(ints[1] = integerObject(ci.totalChanges))
	    || !(ints[2] = integerObject(ci.lastInsertRowid))
	    || !(name = textObject(ci.filename ? ci.filename : "", ci.filename ? strlen(ci.filename) : 0, 0))) {
		return failAllocation();
	}
	for (k = 0; k < 3; k++) {
		put(result, k, ints[k]);
	}
	put(result, 3, booleanObject(ci.autocommit));
	putInteger(result, 4, ci.txnState);
	putInteger(result, 5, ci.readOnly);
	put(result, 6, name);
	putInteger(result, 7, ci.cacheUsed);
	putInteger(result, 8, ci.live[SL_KIND_STATEMENT]);
	putInteger(result, 9, ci.live[SL_KIND_BLOB]);
	putInteger(result, 10, ci.live[SL_KIND_BACKUP]);
	putInteger(result, 11, ci.live[SL_KIND_SESSION]);
	return answer(result);
}

/*	SQLitePrimitives class>>primSetLimit: db index: i value: v
	<primitive: 'primitiveSetLimit' module: 'SQLitePlugin' error: ec>
	i: the plugin's limit index 0..13 (SPEC 3.10.3); v: a SmallInteger,
	< 0 only queries, above the cap clamped to it (ATTACHED also to the
	ATTACH grant of primDbConfig 9).  Answer the previous value. */
EXPORT(sqInt)
primitiveSetLimit(void)
{
	int64_t db, previous;
	sqInt index, value;

	if (!argCount(3) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!rangeAt(1, 0, SL_LIMIT_COUNT - 1, &index) || !smallIntegerAt(2, &value)) {
		return fail(PrimErrBadArgument);
	}
	previous = sl_set_limit(db, (int)index, (int64_t)value);
	return isMisuse(previous) ? failEngine(previous) : answerInteger(previous);
}

/*	SQLitePrimitives class>>primDbConfig: db option: i value: v
	<primitive: 'primitiveDbConfig' module: 'SQLitePlugin' error: ec>
	i: 0 ENABLE_FKEY 1 ENABLE_TRIGGER 2 ENABLE_VIEW 3 DEFENSIVE
	4 TRUSTED_SCHEMA 5 ENABLE_ATTACH_CREATE 6 ENABLE_ATTACH_WRITE
	7 FP_DIGITS 8 ENABLE_COMMENTS 9 ALLOW_ATTACH (the plugin's own: the
	ATTACH grant, which also sets the ATTACHED limit and both ATTACH
	switches); v < 0 only queries; the switches take 0 or 1, FP_DIGITS
	4..23, ALLOW_ATTACH 0..10 (else PrimErrBadArgument).  Answer the value
	in effect. */
EXPORT(sqInt)
primitiveDbConfig(void)
{
	int64_t db, result;
	sqInt option, value;

	if (!argCount(3) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!rangeAt(1, 0, SL_CONFIG_COUNT - 1, &option) || !smallIntegerAt(2, &value)) {
		return fail(PrimErrBadArgument);
	}
	result = sl_db_config(db, (int)option, (int64_t)value);
	return isMisuse(result) ? failEngine(result) : answerInteger(result);
}

/*	SQLitePrimitives class>>primSetHeapLimit: bytes
	<primitive: 'primitiveSetHeapLimit' module: 'SQLitePlugin' error: ec>
	Set the process-wide hard heap limit: 0 the cap, above the cap clamped,
	negative PrimErrBadArgument.  Answer the previous limit. */
EXPORT(sqInt)
primitiveSetHeapLimit(void)
{
	sqInt bytes;
	int64_t previous;

	if (!argCount(1)) {
		return 0;
	}
	if (!rangeAt(0, 0, SMALLINTEGER_MAX, &bytes)) {
		return fail(PrimErrBadArgument);
	}
	previous = sl_set_heap_limit((int64_t)bytes);
	return isMisuse(previous) ? failEngine(previous) : answerInteger(previous);
}


/*** The callback kit (Phase 2 SPEC 4.5) ***/

/* A prepare or a step of a connection that calls back (an image function,
 * aggregate, collation, authorizer or progress block was registered on it:
 * sl_calls_back) runs as an operation of the callback kit when the image
 * gives one (the primitive's last argument, DC-7): the engine call runs on
 * the operation's own stack (4 MiB: the deepest legal SQL shape peaked at
 * 1.56 MB of a 2 MiB thread, slPrivate.h), and the engine's callbacks
 * (slCallback.c) ask the image through it.  While a request waits for the
 * image's answer, the primitive answers the op; the image evaluates the
 * request in the caller's Process and sends the same primitive again
 * (CallbackKitOperation>>run:), which resumes the engine where it asked.
 * The destinations of the call (step's values, header and wideProto;
 * prepare's info words) are the ones of the first send, kept in
 * op.buffers, and re-read there after every switch (R-K1); the arguments
 * of a resend are checked as always, then ignored.  A connection that does
 * not call back runs today's code whatever op it is given (DC-6). */

#define SL_KIT_STACK ((size_t)4 << 20)
#define LOCAL_OOPS 64           /* the objects of one row, before any is stored (stepSink) */

typedef struct {
	int64_t stmt;
	sl_limits l;
	sl_fetch_result r;
	uint32_t ncols;
	uint32_t rows;
	int rc;
	int bad;                /* a destination that no longer fits */
	size_t needBytes;       /* SL_E_NOMEM: the bytes of the row's objects, at most */
} StepOp;

typedef struct {
	int64_t db;
	const uint8_t *text;    /* the SQL in the object, read before the first switch only */
	uint8_t *owned;         /* or a C copy the glue made (a converted String), the op's */
	size_t len, from;
	uint32_t flags, timeout;
	int converted;          /* the offsets go back in characters */
	int64_t result;
	uint32_t out[8];
} PrepareOp;

/* The destinations of a live step operation, before each resume (VM
   stack, at every callback): what the sink writes into between two resumes
   must still be what primitiveStep's first send accepted, because the image
   ran in between (a block may store into op.buffers or make an object
   read-only): values exactly a mutable Array with room for the batch
   (maxRows x the columns), and the wide prototype the op's own (checked by
   the glue just before) or one that wideProtoAt takes (nil refused).  The
   header is written only at the end, where kitWords checks it fully (a
   WordArray); here only what costs no class lookup: words, mutable, 10
   units, so that a header made read-only, nil or bytes stops the batch
   before SQLite goes on (agy's w4 review, A1).  The sink on
   the kit's stack keeps its own cheap checks (R-K2: no isOopImmutable
   there). */
static int
stepDestinationsValid(const void *state, int64_t buffers, int64_t wideProto)
{
	const StepOp *s = state;
	sqInt values = interpreterProxy->fetchPointerofObject(0, (sqInt)buffers);
	sqInt wide = interpreterProxy->fetchPointerofObject(2, (sqInt)buffers);
	sqInt cls;

	sqInt header = interpreterProxy->fetchPointerofObject(1, (sqInt)buffers);

	return interpreterProxy->fetchClassOf(values) == interpreterProxy->classArray()
	       && !interpreterProxy->isOopImmutable(values)
	       && (uint64_t)interpreterProxy->slotSizeOf(values) >= (uint64_t)s->l.maxRows * (uint64_t)s->ncols
	       && ((wide == (sqInt)wideProto && wide != interpreterProxy->nilObject()) || wideProtoOf(wide, &cls))
	       && interpreterProxy->isWords(header) && !interpreterProxy->isOopImmutable(header)
	       && interpreterProxy->byteSizeOf(header) >= 40;
}

/* The destination of a live prepare operation, before each resume: its
   info a mutable WordArray of 8 units at least (prepare is not on the
   path of the rows: its class is checked here too) */
static int
prepareDestinationsValid(const void *state, int64_t buffers, int64_t wideProto)
{
	sqInt info = interpreterProxy->fetchPointerofObject(0, (sqInt)buffers);

	(void)state;
	(void)wideProto;
	return interpreterProxy->isWords(info) && !interpreterProxy->isOopImmutable(info)
	       && interpreterProxy->byteSizeOf(info) >= 32 && interpreterProxy->isMemberOf(info, (char *)"WordArray");
}

/* The ends of a step and of a prepare on the kit (after cbk_run answered
   CBK_RUN_DONE), shared with the kit's resume primitive (SPEC 4.6) */
static int64_t stepFinish(int64_t opIndex, int result);
static int64_t prepareFinish(int64_t opIndex, int result);

/* destinations: step's values (argument 1), header (4) and wideProto (5);
   prepare's info words (5) */
static const cbk_kind_config stepKind = {
	"SQLite step", SL_KIT_STACK, sizeof(StepOp), (1u << 1) | (1u << 4) | (1u << 5), 0, stepDestinationsValid, stepFinish
};
static const cbk_kind_config prepareKind = {
	"SQLite prepare", SL_KIT_STACK, sizeof(PrepareOp), 1u << 5, 0, prepareDestinationsValid, prepareFinish
};
static const cbk_kind_config *const kitKinds[2] = { &stepKind, &prepareKind };

/* Whether the last operation started took the SQL buffer it was given */
static int kitTookBuffer;

#ifdef SL_TESTING
/* The sends that took the kit path (gluetest: a connection without
   callbacks never does, DC-6) */
unsigned sl_glue_kit_entries;
#endif

/* What a step's sink of an operation needs (on the operation's stack) */
typedef struct {
	cbk_op *op;
	StepOp *s;
	sqInt *oops;
} KitSink;

/* CBK_KIT_STACK_BEGIN: the code below runs on an operation's stack (R-K2):
   only the proxy calls the kit allows, never stackValue (the destinations
   come from op.buffers) */

/* The bytes the objects of a row take at most (headers included; text as
   wide as it may get) */
static size_t
rowObjectBytes(const sl_value *row, uint32_t ncols)
{
	size_t bytes = 64;
	uint32_t k;

	for (k = 0; k < ncols; k++) {
		bytes += 32;
		if (row[k].type == SL_TEXT) {
			bytes += 4 * row[k].n;
		} else if (row[k].type == SL_BLOB) {
			bytes += row[k].n;
		}
	}
	return bytes;
}

/* stepSink for an operation: the destinations re-read from op.buffers for
   every row (a callback may have run the image since the last one) */
static int
stepKitSink(void *ctx, const sl_value *row, uint32_t ncols)
{
	KitSink *x = ctx;
	sqInt values = cbk_destination(x->op, 0), wide = cbk_destination(x->op, 2), wideClass;
	uint32_t k;
	size_t base;

	if (ncols != x->s->ncols || interpreterProxy->isIntegerObject(values)
	    || interpreterProxy->fetchClassOf(values) != interpreterProxy->classArray()
	    || (size_t)(x->s->rows + 1) * ncols > (size_t)interpreterProxy->slotSizeOf(values)
	    || interpreterProxy->isIntegerObject(wide)) {
		x->s->bad = 1;
		return 1;
	}
	if (x->oops == NULL) {
		return SL_SINK_NO_BUFFER;
	}
	wideClass = interpreterProxy->fetchClassOf(wide);
	for (k = 0; k < ncols; k++) {
		if (!(x->oops[k] = valueObject(&row[k], wideClass))) {
			/* the row stays pending (NEED_GC, or no row: the image makes
			   room, stepWithKit); the VM's failure code is cleared, or the
			   kit would fail the primitive and lose the rows of the batch */
			if (interpreterProxy->failed()) {
				interpreterProxy->primitiveFailFor(0);
			}
			x->s->needBytes = rowObjectBytes(row, ncols);
			return 1;
		}
	}
	base = (size_t)x->s->rows * ncols;
	for (k = 0; k < ncols; k++) {
		put(values, (sqInt)(base + k), x->oops[k]);
	}
	x->s->rows++;
	return 0;
}

static int
stepBody(cbk_op *op, void *state)
{
	StepOp *s = state;
	sqInt local[LOCAL_OOPS];
	KitSink x;

	x.op = op;
	x.s = s;
	x.oops = s->ncols > LOCAL_OOPS ? sl_alloc((size_t)s->ncols * sizeof(sqInt)) : local;
	s->rc = sl_fetch_op(s->stmt, &s->l, stepKitSink, &x, &s->r, op);
	if (x.oops != local && x.oops != NULL) {
		sl_free(x.oops);
	}
	return 0;
}

static int
prepareBody(cbk_op *op, void *state)
{
	PrepareOp *p = state;
	uint8_t *sql = p->owned;
	size_t tail = 0;
	int64_t errOffset = -1;

	kitTookBuffer = 1;
	if (sql == NULL) {
		/* R-K4: SQLite reads the SQL while it calls back: a C copy */
		if ((sql = sl_alloc(p->len + 1)) == NULL) {
			p->result = SL_SQLITE_NOMEM;
			return 0;
		}
		if (p->len != 0) {
			memcpy(sql, p->text, p->len);
		}
		sql[p->len] = 0;
	}
	p->text = NULL;
	p->owned = NULL;
	p->result = sl_prepare_op(p->db, sql, p->len, p->from, p->flags, p->timeout, &tail, &errOffset, p->out, op);
	if (!isMisuse(p->result) && p->converted) {
		if (errOffset >= 0) {
			errOffset = (int64_t)sl_utf8_count(sql, p->len, 0, (size_t)errOffset);
		}
		tail = sl_utf8_count(sql, p->len, 0, tail);
	}
	sl_free(sql);
	p->out[0] = (uint32_t)tail;
	p->out[1] = errOffset < 0 ? NONE_OFFSET : (uint32_t)errOffset;
	return 0;
}

/* CBK_KIT_STACK_END */

/* A WordArray destination of the finished operation (exactly, as the
   first send took it: a WideString or a Bitmap is words too), mutable, of
   at least units, or 0 */
static void *
kitWords(int i, size_t units)
{
	sqInt oop = cbk_destination(cbk_finished(), i);

	if (!interpreterProxy->isWords(oop) || interpreterProxy->isOopImmutable(oop)
	    || (size_t)interpreterProxy->byteSizeOf(oop) < units * 4
	    || !interpreterProxy->isMemberOf(oop, (char *)"WordArray")) {
		return NULL;
	}
	return interpreterProxy->firstIndexableField(oop);
}

/* Whether op is a CallbackKitOperation with an id, the resend of a live (or
   a closed) operation (cbk_run checks it again) */
static int
isResend(sqInt op)
{
	return op != interpreterProxy->nilObject() && cbk_op_id(op) != 0;
}

/* primitivePrepare on the kit: converted is the C copy of the SQL the glue
   made (a String with non-ASCII characters), else NULL and text points
   into the object */
static sqInt
prepareWithKit(int64_t db, sqInt sqlOop, sqInt infoOop, sqInt op, uint8_t *converted, const uint8_t *text, size_t len,
               size_t from, uint32_t flags, uint32_t timeout)
{
	PrepareOp p;
	sqInt rc;
	int ignored;

	if (op == sqlOop || op == infoOop) {
		sl_free(converted);
		return fail(PrimErrBadArgument);
	}
	memset(&p, 0, sizeof p);
	p.db = db;
	p.text = text != NULL ? text : (const uint8_t *)"";
	p.owned = converted;
	p.len = len;
	p.from = from;
	p.flags = flags;
	p.timeout = timeout;
	p.converted = converted != NULL;
	kitTookBuffer = 0;
#ifdef SL_TESTING
	sl_glue_kit_entries++;
#endif
	rc = cbk_run(&prepareKind, 0, (uint64_t)db, prepareBody, &p, &ignored);
	if (!kitTookBuffer) {
		sl_free(converted);      /* a resend: the operation has its own */
	}
	sliceOver();
	if (rc == CBK_RUN_FAILED) {
		return 0;
	}
	if (rc == CBK_RUN_PENDING) {
		return cbk_return_pending(0);
	}
	return (sqInt)prepareFinish(0, ignored);
}

static int64_t
prepareFinish(int64_t opIndex, int ignored)
{
	PrepareOp *f = cbk_state(cbk_finished());
	int64_t result = f->result;
	uint32_t *info;

	(void)opIndex;
	(void)ignored;
	sliceOver();
	if (isMisuse(result)) {
		cbk_release();
		return failEngine(result);
	}
	if ((info = kitWords(0, 8)) == NULL) {
		/* the op keeps its id: the image signals the kit's error
		   (CallbackKitError), as for a refusal before a resume */
		cbk_release_refused();
		if (sl_check(result, SL_KIND_STATEMENT) == 0) {
			sl_release(result);      /* the image never gets its handle (agy u6 A5) */
		}
		return fail(PrimErrBadArgument);
	}
	memcpy(info, f->out, sizeof f->out);
	cbk_release();
	return answerInteger(result);
}

/* primitiveStep on the kit (its arguments checked) */
static sqInt
stepWithKit(int64_t stmt, const sl_limits *l, uint32_t ncols)
{
	StepOp s;
	sqInt rc;
	int ignored;

	memset(&s, 0, sizeof s);
	s.stmt = stmt;
	s.l = *l;
	s.ncols = ncols;
#ifdef SL_TESTING
	sl_glue_kit_entries++;
#endif
	rc = cbk_run(&stepKind, 0, (uint64_t)stmt, stepBody, &s, &ignored);
	if (rc == CBK_RUN_FAILED) {
		sliceOver();
		return 0;
	}
	if (rc == CBK_RUN_PENDING) {
		sliceOver();
		return cbk_return_pending(0);
	}
	return (sqInt)stepFinish(0, ignored);
}

static int64_t
stepFinish(int64_t opIndex, int ignored)
{
	StepOp *f = cbk_state(cbk_finished());
	uint32_t out[10], *header;
	int result = f->rc;

	(void)ignored;
	sliceOver();
	if (f->bad) {
		cbk_release();
		return fail(PrimErrBadArgument);
	}
	if (result == SL_E_NOMEM) {
		/* the row stays pending: the image makes room and steps again (a
		   fresh operation), not the VM's retry of PrimErrNoMemory (R12),
		   which ends in a read through a pointer its full GC does not
		   update (cbk_return_no_room) */
		size_t bytes = f->needBytes;

		cbk_release();
		return cbk_return_no_room((sqInt)opIndex, bytes);
	}
	if (isMisuse(result)) {
		cbk_release();
		return failEngine(result);
	}
	out[0] = f->r.rows;
	out[1] = f->r.flags;
	out[2] = saturated32(f->r.elapsedUs);
	out[3] = saturated32(f->r.bytes);
	out[4] = (uint32_t)f->r.autocommitBefore;
	out[5] = (uint32_t)f->r.autocommitAfter;
	out[6] = f->r.utf8Column;
	out[7] = f->r.callbacks;
	out[8] = f->r.execution;
	out[9] = 0;
	if ((header = kitWords(1, 10)) == NULL) {
		cbk_release_refused();      /* (as in prepareWithKit) */
		return fail(PrimErrBadArgument);
	}
	memcpy(header, out, sizeof out);
	cbk_release();
	return answerInteger(result);
}


/*** Statements ***/

/*	SQLitePrimitives class>>primPrepare: db sql: sql from: offset flags: flags
		timeout: ms info: infoWords
	<primitive: 'primitivePrepare' module: 'SQLitePlugin' error: ec>
	sql: bytes without a 0 unit (CS-M14): a ByteArray is UTF-8 as it is, an
	all-ASCII ByteString or ByteSymbol is passed as it is, other Strings are
	encoded to UTF-8 in C.  offset: 0, or > 0 only for a ByteArray, at most
	its size.  flags: bit0 PERSISTENT, bit1 NO_VTAB, bit2 FROM_DDL.  ms: the
	deadline of a schema load (0 none).  infoWords: a mutable WordArray of at
	least 8 units, distinct from sql, written at return: [0] tail offset
	(bytes for a ByteArray, characters for a String), [1] error offset
	(same unit; 16rFFFFFFFF none), [2] column count, [3] parameter count,
	[4] read-only, [5] isexplain, [6..7] 0.  Answer a statement handle, 0
	(the rest holds no statement), SQLite's code, -1 TIMEOUT, -3
	TABLE_FULL, -4 BAD_VALUE (a surrogate in a WideString), -7
	BACKUP_DESTINATION.
	primPrepare: ... info: infoWords op: anOpOrNil (7 arguments, DC-7): on
	a connection that calls back (sl_calls_back), an operation of the
	callback kit (a CallbackKitOperation, run by its run:), whose authorizer
	and progress block ask the image: the primitive answers the op while a
	request waits for its answer, and is sent again; the SQL is copied
	first (R-K4), infoWords is kept in op.buffers.  Elsewhere the op is
	ignored. */
EXPORT(sqInt)
primitivePrepare(void)
{
	Text sql;
	Units info;
	sqInt from, flags, timeout, op;
	int64_t db, result, errOffset = -1;
	uint32_t out[8];
	size_t tail = 0, len;
	uint8_t *buffer = NULL;
	const uint8_t *text;
	int converted, rc;

	if (!argCountOrOp(6) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	op = opArgument(6);
	if (isResend(op) && sl_calls_back(db)) {
		/* the resend of a live operation: the kit ignores its SQL (the
		   operation has its own copy), so neither its scan nor its UTF-8
		   conversion is done again (agy u6 A15: O(length) per callback of
		   the authorizer); the cheap checks only */
		Units u;

		if (!unitsOf(arg(1), 1, 1, &u) || !wordsAt(5, &info) || info.oop == u.oop || op == u.oop || op == info.oop) {
			return fail(PrimErrBadArgument);
		}
		return prepareWithKit(db, u.oop, info.oop, op, NULL, NULL, 0, 0, 0, 0);
	}
	if (!nameAt(1, &sql) || !wordsAt(5, &info) || info.oop == sql.u.oop) {
		return fail(PrimErrBadArgument);
	}
	if (!smallIntegerAt(2, &from) || !rangeAt(3, 0, SL_PREPARE_ALL, &flags) || !rangeAt(4, 0, UINT32_MAX, &timeout)) {
		return fail(PrimErrBadArgument);
	}
	if (from > 0 && !sql.isByteArray) {
		return fail(PrimErrBadArgument);
	}
	if (from < 0 || (usqInt)from > sql.u.units) {
		return fail(PrimErrBadIndex);
	}
	if (checkDestination(&info, 8)) {
		return 0;
	}
	memset(out, 0, sizeof out);
	converted = sql.u.words || (!sql.isByteArray && !sql.ascii);   /* a WideString always */
	if (converted) {
		if ((rc = cstringOf(&sql, (char **)&buffer)) != 0) {
			sl_free(buffer);
			out[0] = (uint32_t)sql.u.units;
			out[1] = NONE_OFFSET;
			memcpy(info.base, out, sizeof out);
			return answerInteger(rc);
		}
		text = buffer;
		len = strlen((const char *)buffer);
	} else {
		text = sql.u.base;
		len = sql.u.units;
	}
	if (op != interpreterProxy->nilObject() && sl_calls_back(db)) {
		return prepareWithKit(db, sql.u.oop, info.oop, op, converted ? buffer : NULL, text, len, (size_t)from,
		                      (uint32_t)flags, (uint32_t)timeout);
	}
	result = sl_prepare(db, text != NULL ? text : (const uint8_t *)"", len, (size_t)from, (uint32_t)flags,
	                    (uint32_t)timeout, &tail, &errOffset, out);
	if (isMisuse(result)) {
		sl_free(buffer);
		sliceOver();
		return failEngine(result);
	}
	if (converted) {
		/* the offsets in characters: the copy is valid UTF-8 */
		if (errOffset >= 0) {
			errOffset = (int64_t)sl_utf8_count(buffer, len, 0, (size_t)errOffset);
		}
		tail = sl_utf8_count(buffer, len, 0, tail);
	}
	sl_free(buffer);
	out[0] = (uint32_t)tail;
	out[1] = errOffset < 0 ? NONE_OFFSET : (uint32_t)errOffset;
	memcpy(info.base, out, sizeof out);
	sliceOver();
	return answerInteger(result);
}

/* An Array of n texts of the statement (column names, declared types,
   parameter names; nil where SQLite has none), or 0 */
static sqInt
statementTexts(int64_t stmt, int what, uint32_t n, int first)
{
	sqInt array = instantiate(interpreterProxy->classArray(), n);
	uint32_t k;

	for (k = 0; array && k < n; k++) {
		size_t bytes;
		const char *s = sl_statement_text(stmt, what, (int)k + first, &bytes);
		sqInt oop = interpreterProxy->nilObject();

		if (s != NULL && !(oop = textObject(s, bytes, 0))) {
			return 0;
		}
		put(array, k, oop);
	}
	return array;
}

/*	SQLitePrimitives class>>primStatementInfo: stmt
	<primitive: 'primitiveStatementInfo' module: 'SQLitePlugin' error: ec>
	Answer an Array of 7: sqlite3_sql, sqlite3_expanded_sql or nil, the
	column names (an Array), the declared types (an Array: a String or nil
	each), the parameter names (an Array: '?1' ':r' '@s' '$b', or nil for an
	anonymous ?), sqlite3_stmt_busy and sqlite3_stmt_readonly (Booleans).
	Texts are Strings, or ByteArrays of UTF-8 when not Latin-1. */
EXPORT(sqInt)
primitiveStatementInfo(void)
{
	int64_t stmt;
	sl_stmt_info_t si;
	sqInt result, sql, expanded, names, types, params;
	size_t bytes;
	const char *s;
	char *e;
	int rc;

	if (!argCount(1) || !handleAt(0, SL_KIND_STATEMENT, &stmt)) {
		return 0;
	}
	if ((rc = sl_statement_info(stmt, &si)) != 0) {
		return failEngine(rc);
	}
	if (!(result = instantiate(interpreterProxy->classArray(), 7))) {
		return failAllocation();
	}
	s = sl_statement_text(stmt, SL_STMT_SQL, 0, &bytes);
	if (!(sql = textObject(s ? s : "", s ? bytes : 0, 0))) {
		return failAllocation();
	}
	expanded = interpreterProxy->nilObject();
	if ((e = sl_expanded_sql(stmt, &bytes)) != NULL) {
		expanded = textObject(e, bytes, 0);
		sl_free(e);
		if (!expanded) {
			return failAllocation();
		}
	}
	if (!(names = statementTexts(stmt, SL_STMT_COLUMN_NAME, si.columns, 0))
	    || !(types = statementTexts(stmt, SL_STMT_DECLTYPE, si.columns, 0))
	    || !(params = statementTexts(stmt, SL_STMT_PARAMETER_NAME, si.parameters, 1))) {
		return failAllocation();
	}
	put(result, 0, sql);
	put(result, 1, expanded);
	put(result, 2, names);
	put(result, 3, types);
	put(result, 4, params);
	put(result, 5, booleanObject(si.busy));
	put(result, 6, booleanObject(si.readOnly));
	return answer(result);
}

/* A parameter (SPEC 3.12) into *v: 1, or 0 for a class or format the
   plugin does not bind (PrimErrBadArgument: the image converts or refuses
   before the call, and a forwarder must reach the VM's retry).  An Integer
   outside int64 becomes SL_BAD with reason 2. */
static int
parameterOf(sqInt oop, sl_value *v)
{
	Units u;
	sqInt cls;
	int64_t i;
	int r;

	memset(v, 0, sizeof *v);
	if (oop == interpreterProxy->nilObject()) {
		v->type = SL_NULL;
		return 1;
	}
	if (oop == interpreterProxy->trueObject() || oop == interpreterProxy->falseObject()) {
		v->type = SL_INTEGER;
		v->i = oop == interpreterProxy->trueObject();
		return 1;
	}
	if ((r = int64Of(oop, &i)) != 0) {
		if (r < 0) {
			v->type = SL_BAD;
			v->i = 2;
		} else {
			v->type = SL_INTEGER;
			v->i = i;
		}
		return 1;
	}
	if (interpreterProxy->isFloatObject(oop)) {
		v->type = SL_FLOAT;
		v->d = interpreterProxy->floatValueOf(oop);
		return 1;
	}
	if (!unitsOf(oop, 1, 1, &u)) {
		return 0;
	}
	cls = interpreterProxy->fetchClassOf(oop);
	if (cls == interpreterProxy->classByteArray()) {
		v->type = SL_BLOB;
		v->p = u.base;
		v->n = u.units;
		return 1;
	}
	/* TEXT from the four string classes only (glue-3): ByteString (the
	   proxy's classString), ByteSymbol, WideString, WideSymbol (by name: the
	   proxy has no class for them); a WordArray, a Bitmap or another bytes
	   class is a misuse */
	if (u.words ? !interpreterProxy->isMemberOf(oop, (char *)"WideString")
	                  && !interpreterProxy->isMemberOf(oop, (char *)"WideSymbol")
	            : cls != interpreterProxy->classString()
	                  && !interpreterProxy->isMemberOf(oop, (char *)"ByteSymbol")) {
		return 0;
	}
	v->type = SL_TEXT;
	v->enc = u.words ? SL_ENC_UTF32 : SL_ENC_LATIN1;
	v->p = u.base;
	v->n = u.units;
	return 1;
}

/*	SQLitePrimitives class>>primBind: stmt values: anArray kinds: kindsOrNil
		info: infoWords
	<primitive: 'primitiveBind' module: 'SQLitePlugin' error: ec>
	anArray: an Array whose size is the parameter count, of nil, Booleans,
	Integers, Floats, ByteStrings, ByteSymbols, WideStrings, WideSymbols and
	ByteArrays (anything else: PrimErrBadArgument).  kindsOrNil: nil or a
	ByteArray of that size: 0 by class, 1 a ByteArray bound as UTF-8 TEXT
	after validation.  infoWords: a mutable WordArray of at least 2 units,
	distinct from the others, written at return: [0] the 1-based index of
	the parameter that stopped the bind (0 none), [1] the reason (2 an
	Integer outside int64, 3 NaN, 4 a code point UTF-8 cannot hold, 5
	invalid UTF-8 in a kind-1 ByteArray; 0 none).  The statement is reset
	first.  Answer 0, SQLite's code (25 RANGE, 18 TOOBIG, 7 NOMEM), -4
	BAD_VALUE, -5 BAD_UTF8 (nothing stays bound after these), or -7.
	Accessor depth 1. */
EXPORT(sqInt)
primitiveBind(void)
{
	int64_t stmt;
	sqInt values, kinds;
	Units kindBytes, info;
	sl_stmt_info_t si;
	size_t n, k;
	uint32_t out[2] = { 0, 0 };
	int rc = 0, reason = 0;

	if (!argCount(4) || !handleAt(0, SL_KIND_STATEMENT, &stmt)) {
		return 0;
	}
	values = arg(1);
	kinds = arg(2);
	if (!isArray(values) || !wordsAt(3, &info) || info.oop == values || info.oop == kinds) {
		return fail(PrimErrBadArgument);
	}
	if (kinds != interpreterProxy->nilObject() && !byteArrayOf(kinds, &kindBytes)) {
		return fail(PrimErrBadArgument);
	}
	if (sl_statement_info(stmt, &si) != 0) {
		return fail(PrimErrNotFound);
	}
	n = (size_t)interpreterProxy->slotSizeOf(values);
	if (n != si.parameters || (kinds != interpreterProxy->nilObject() && kindBytes.units != n)) {
		return fail(PrimErrBadArgument);
	}
	/* every element is checked before the statement is touched */
	for (k = 0; k < n; k++) {
		sqInt element = interpreterProxy->fetchPointerofObject((sqInt)k, values);
		sl_value v;
		int kind = kinds == interpreterProxy->nilObject() ? 0 : ((const uint8_t *)kindBytes.base)[k];

		if (!parameterOf(element, &v)) {
			return fail(PrimErrBadArgument);
		}
		if (kind > 1 || (kind == 1 && v.type != SL_BLOB)) {
			return fail(PrimErrBadArgument);
		}
	}
	if (checkDestination(&info, 2)) {
		return 0;
	}
	rc = sl_bind_start(stmt, (int)n);
	for (k = 0; rc == 0 && k < n; k++) {
		sqInt element = interpreterProxy->fetchPointerofObject((sqInt)k, values);
		sl_value v;
		int kind = kinds == interpreterProxy->nilObject() ? 0 : ((const uint8_t *)kindBytes.base)[k];

		parameterOf(element, &v);
		rc = sl_bind(stmt, (int)k + 1, &v, kind, &reason);
		if (rc != 0) {
			out[0] = (uint32_t)k + 1;
			out[1] = (uint32_t)reason;
		}
	}
	sliceOver();
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	memcpy(info.base, out, sizeof out);
	return answerInteger(rc);
}

/* What one fetch call builds (the sink of sl_fetch) */
typedef struct {
	sqInt values;           /* the destination Array */
	size_t slots;           /* its slotSizeOf */
	uint32_t ncols;
	uint32_t rows;          /* rows stored */
	sqInt wideClass;
	sqInt *oops;            /* one row's objects, built before any is stored */
	int bad;                /* a row that would not fit (never: the entry check) */
} StepSink;

static int
stepSink(void *ctx, const sl_value *row, uint32_t ncols)
{
	StepSink *x = ctx;
	uint32_t k;
	size_t base;

	if (ncols != x->ncols || (size_t)(x->rows + 1) * ncols > x->slots) {
		x->bad = 1;
		return 1;
	}
	if (x->oops == NULL) {
		return SL_SINK_NO_BUFFER;   /* the engine resets the statement and answers 7 */
	}
	for (k = 0; k < ncols; k++) {
		if (!(x->oops[k] = valueObject(&row[k], x->wideClass))) {
			return 1;
		}
	}
	base = (size_t)x->rows * ncols;
	for (k = 0; k < ncols; k++) {
		put(x->values, (sqInt)(base + k), x->oops[k]);
	}
	x->rows++;
	return 0;
}

/*	SQLitePrimitives class>>primStep: stmt into: values max: maxRows
		limits: limitsWords header: headerWords wide: wideProto
	<primitive: 'primitiveStep' module: 'SQLitePlugin' error: ec>
	Fetch up to maxRows (1..4096) rows into values (a mutable Array of at
	least maxRows x the statement's column count, a new one for every
	call), row r (0-based) in slots r * ncols + 1 .. (r + 1) * ncols.
	limitsWords (a WordArray, >= 8 units, read at entry): [0] byte cap (0 the
	default), [1] time slice ms (0 none, 16rFFFFFFFF the default), [2] the
	remaining timeout ms (0 none), [3] text mode (0 replace, 1 strict, 2
	raw), [4] the execution the cursor started with (0 do not check),
	[5..7] 0.  headerWords (a mutable WordArray, >= 10 units, written at return):
	[0] rows written, [1] flags, [2] elapsed us, [3] estimated bytes, [4]
	autocommit before, [5] after, [6] the column of a strict-mode UTF-8
	error, [7] progress callbacks, [8] the execution counter, [9] 0.
	wideProto: an empty words object of the class for TEXT above 0xFF
	(WideString new).  values, limitsWords, headerWords and wideProto are
	distinct.  Answer 100 ROW, 101 DONE, -1 TIMEOUT, -2 NEED_GC, -5
	BAD_UTF8, -7 BACKUP_DESTINATION, -8 COLUMNS_CHANGED, -10 STALE_CURSOR,
	5/6 BUSY/LOCKED, 7, or another SQLite code (SPEC 3.10.6); fail with
	PrimErrNoMemory when no row could be built (the row stays pending).
	primStep: ... wide: wideProto op: anOpOrNil (7 arguments, DC-7): on a
	connection that calls back, an operation of the callback kit, whose
	functions, aggregates, collations, authorizer and progress block ask the
	image: the primitive answers the op while a request waits for its
	answer, and is sent again; the rows of the batch go to the values,
	header and wideProto of the first send (op.buffers).  Its timeout
	excludes the time spent in the image, its time slice does not, and
	header [2] is the time spent in SQLite when the call is timed (a timeout
	or a progress block: the image's time is measured only then, two clock
	reads per callback), else it includes the image's blocks.  When no row
	could be built it
	answers the op made fresh again with requestArgs the row's bytes (the
	image makes room and steps again), not PrimErrNoMemory.  Elsewhere the
	op is ignored. */
EXPORT(sqInt)
primitiveStep(void)
{
	int64_t stmt, ncols;
	sqInt values, wideClass, maxRows, op, local[LOCAL_OOPS];
	Units limits, header;
	uint32_t lim[8], out[10];
	sl_limits l;
	sl_fetch_result r;
	StepSink x;
	size_t slots;
	int rc;

	if (!argCountOrOp(6) || !handleAt(0, SL_KIND_STATEMENT, &stmt)) {
		return 0;
	}
	values = arg(1);
	if (!isArray(values) || !wordsAt(3, &limits) || limits.units < 8 || !wordsAt(4, &header)
	    || !wideProtoAt(5, &wideClass)
	    || values == limits.oop || values == header.oop || values == arg(5)
	    || header.oop == limits.oop || header.oop == arg(5)) {
		return fail(PrimErrBadArgument);
	}
	memcpy(lim, limits.base, sizeof lim);
	if (!rangeAt(2, 1, 4096, &maxRows) || lim[3] > SL_TEXT_RAW || lim[5] != 0 || lim[6] != 0 || lim[7] != 0) {
		return fail(PrimErrBadArgument);
	}
	if (interpreterProxy->isOopImmutable(values) || interpreterProxy->isOopImmutable(header.oop)) {
		return fail(PrimErrNoModification);
	}
	ncols = sl_statement_columns(stmt);
	if (isMisuse(ncols)) {
		return failEngine(ncols);
	}
	slots = (size_t)interpreterProxy->slotSizeOf(values);
	if ((uint64_t)maxRows * (uint64_t)ncols > (uint64_t)slots || header.units < 10) {
		return fail(PrimErrBadArgument);
	}
	l.maxRows = (uint32_t)maxRows;
	l.byteCap = lim[0];
	l.sliceMs = lim[1];
	l.timeoutMs = lim[2];
	l.textMode = lim[3];
	l.execution = lim[4];
	op = opArgument(6);
	if (op != interpreterProxy->nilObject() && sl_calls_back(stmt)) {
		if (op == values || op == limits.oop || op == header.oop || op == arg(5)) {
			return fail(PrimErrBadArgument);
		}
		return stepWithKit(stmt, &l, (uint32_t)ncols);
	}
	x.values = values;
	x.slots = slots;
	x.ncols = (uint32_t)ncols;
	x.rows = 0;
	x.wideClass = wideClass;
	x.bad = 0;
	x.oops = local;
	if (ncols > LOCAL_OOPS) {
		/* NULL when SQLite's heap refuses it: the sink then refuses the
		   first row and the engine answers 7 with the statement reset and
		   the header filled, as for any buffer of the plugin's own (SPEC
		   3.9); a statement that answers no row needs no buffer */
		x.oops = sl_alloc((size_t)ncols * sizeof(sqInt));
	}
	rc = sl_fetch(stmt, &l, stepSink, &x, &r);
	if (x.oops != local && x.oops != NULL) {
		sl_free(x.oops);
	}
	sliceOver();
	if (x.bad) {
		return fail(PrimErrBadArgument);
	}
	if (rc == SL_E_NOMEM) {
		return failAllocation();   /* the row stays pending; the VM retries after a GC (R12) */
	}
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	if (interpreterProxy->failed()) {
		interpreterProxy->primitiveFailFor(0);   /* NEED_GC: the k rows are the answer (R11) */
	}
	out[0] = r.rows;
	out[1] = r.flags;
	out[2] = saturated32(r.elapsedUs);
	out[3] = saturated32(r.bytes);
	out[4] = (uint32_t)r.autocommitBefore;
	out[5] = (uint32_t)r.autocommitAfter;
	out[6] = r.utf8Column;
	out[7] = r.callbacks;
	out[8] = r.execution;
	out[9] = 0;
	memcpy(header.base, out, sizeof out);
	return answerInteger(rc);
}

/*	SQLitePrimitives class>>primReset: stmt clear: aBoolean
	<primitive: 'primitiveReset' module: 'SQLitePlugin' error: ec>
	sqlite3_reset (and with true sqlite3_clear_bindings); the pending row is
	dropped and the execution counter incremented.  Answer sqlite3_reset's
	code (it repeats the last step's error), or -7. */
EXPORT(sqInt)
primitiveReset(void)
{
	int64_t stmt;
	int clear, rc;

	if (!argCount(2) || !handleAt(0, SL_KIND_STATEMENT, &stmt)) {
		return 0;
	}
	if (!booleanAt(1, &clear)) {
		return fail(PrimErrBadArgument);
	}
	rc = sl_reset(stmt, clear);
	sliceOver();
	return isMisuse(rc) ? failEngine(rc) : answerInteger(rc);
}


/*** The image's blocks (Phase 2 SPEC 4.5; slCallback.c) ***/

/* A checked name as a NUL-terminated UTF-8 copy (sl_free it): 1, or 0
   with the answer to give in *rc (7 no memory, -4 a surrogate) */
static int
cname(const Text *t, char **out, int *rc)
{
	*out = NULL;
	if ((*rc = cstringOf(t, out)) != 0) {
		sl_free(*out);
		*out = NULL;
		return 0;
	}
	return 1;
}

/* The answer of a registration: SQLite's code, or the failure of a misuse */
static sqInt
answerRegistration(int rc)
{
	sliceOver();
	return isMisuse(rc) ? failEngine(rc) : answerInteger(rc);
}

/*	SQLitePrimitives class>>primCreateFunction: db name: name arguments: nArg
		flags: flags kind: kind tag: tag
	<primitive: 'primitiveCreateFunction' module: 'SQLitePlugin' error: ec>
	An image function of db: kind 0 scalar, 1 aggregate, 2 window; nArg -1
	(any) .. 1000; flags bit0 deterministic, bit1 innocuous (else
	SQLITE_DIRECTONLY: the schema cannot call it, DC-28); tag the registry
	index (>= 1) of the block the requests name (slCallback.c gives their
	shapes), 0 to remove the function of that name and arity.  The
	connection calls back from then on: its prepares and steps given an op
	run on the callback kit.  Answer SQLite's code (0), -4 (a surrogate in
	the name), 7. */
EXPORT(sqInt)
primitiveCreateFunction(void)
{
	int64_t db;
	sqInt nArg, flags, kind, tag;
	Text t;
	char *name;
	int rc;

	if (!argCount(6) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!nameAt(1, &t) || !rangeAt(2, -1, 1000, &nArg) || !rangeAt(3, 0, SL_FUNC_FLAGS, &flags)
	    || !rangeAt(4, SL_FUNC_SCALAR, SL_FUNC_WINDOW, &kind) || !rangeAt(5, 0, INT32_MAX, &tag)) {
		return fail(PrimErrBadArgument);
	}
	if (!cname(&t, &name, &rc)) {
		return answerInteger(rc);
	}
	rc = sl_create_function(db, name, (int)nArg, (uint32_t)flags, (int)kind, (int32_t)tag);
	sl_free(name);
	return answerRegistration(rc);
}

/*	SQLitePrimitives class>>primCreateCollation: db name: name tag: tag
	<primitive: 'primitiveCreateCollation' module: 'SQLitePlugin' error: ec>
	An image collation of db (its requests: two Strings; its answers: an
	Integer whose sign is the order); tag 0 removes it.  Answer SQLite's
	code, -4, 7. */
EXPORT(sqInt)
primitiveCreateCollation(void)
{
	int64_t db;
	sqInt tag;
	Text t;
	char *name;
	int rc;

	if (!argCount(3) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!nameAt(1, &t) || !rangeAt(2, 0, INT32_MAX, &tag)) {
		return fail(PrimErrBadArgument);
	}
	if (!cname(&t, &name, &rc)) {
		return answerInteger(rc);
	}
	rc = sl_create_collation(db, name, (int32_t)tag);
	sl_free(name);
	return answerRegistration(rc);
}

/*	SQLitePrimitives class>>primSetAuthorizer: db tag: tag
	<primitive: 'primitiveSetAuthorizer' module: 'SQLitePlugin' error: ec>
	The image's authorizer of db, asked after the plugin's own for what that
	one allows (tag 0: none); the statements prepared before are authorized
	again at their next step.  Outside a kit operation (a blob open, a
	changeset apply, a session) it denies.  Answer 0. */
EXPORT(sqInt)
primitiveSetAuthorizer(void)
{
	int64_t db;
	sqInt tag;

	if (!argCount(2) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!rangeAt(1, 0, INT32_MAX, &tag)) {
		return fail(PrimErrBadArgument);
	}
	return answerRegistration(sl_set_authorizer(db, (int32_t)tag));
}

/*	SQLitePrimitives class>>primSetProgress: db period: ms tag: tag
	<primitive: 'primitiveSetProgress' module: 'SQLitePlugin' error: ec>
	The image's progress block of db, asked at most once per ms (1 ..
	2^31 - 1) of SQLite time during an operation (tag 0: none, and ms is
	ignored).  Answer 0. */
EXPORT(sqInt)
primitiveSetProgress(void)
{
	int64_t db;
	sqInt ms, tag;

	if (!argCount(3) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!rangeAt(1, 0, INT32_MAX, &ms) || !rangeAt(2, 0, INT32_MAX, &tag) || (tag != 0 && ms < 1)) {
		return fail(PrimErrBadArgument);
	}
	return answerRegistration(sl_set_progress(db, (uint32_t)ms, (int32_t)tag));
}


/*** Backups, blobs, images ***/

/*	SQLitePrimitives class>>primBackupInit: dst schema: dName from: src
		schema: sName
	<primitive: 'primitiveBackupInit' module: 'SQLitePlugin' error: ec>
	dst and src: two distinct connections; the names: bytes.  Answer a
	backup handle, SQLite's code (primLastError: dst has the message), -3,
	-4 (a surrogate in a name), or -7 when either connection is already a
	backup destination. */
EXPORT(sqInt)
primitiveBackupInit(void)
{
	int64_t dst, src, result;
	Text dName, sName;
	char *cd = NULL, *cs = NULL;
	int rc;

	if (!argCount(4) || !handleAt(0, SL_KIND_CONNECTION, &dst) || !handleAt(2, SL_KIND_CONNECTION, &src)) {
		return 0;
	}
	if (!nameAt(1, &dName) || !nameAt(3, &sName) || dst == src) {
		return fail(PrimErrBadArgument);
	}
	if ((rc = cstringOf(&dName, &cd)) != 0 || (rc = cstringOf(&sName, &cs)) != 0) {
		sl_free(cd);
		sl_free(cs);
		return answerInteger(rc);
	}
	result = sl_backup_init(dst, cd, src, cs);
	sl_free(cd);
	sl_free(cs);
	sliceOver();
	return isMisuse(result) ? failEngine(result) : answerInteger(result);
}

/*	SQLitePrimitives class>>primBackupStep: backup pages: n header: headerWords
	<primitive: 'primitiveBackupStep' module: 'SQLitePlugin' error: ec>
	n: 1..1024 pages.  headerWords (a mutable WordArray, >= 4 units, written at
	return): [0] remaining, [1] page count, [2] elapsed us, [3] 0.  Answer
	0 (more to copy), 101 DONE, 5/6 (retry later), or another code. */
EXPORT(sqInt)
primitiveBackupStep(void)
{
	int64_t backup;
	sqInt pages;
	Units header;
	sl_backup_info bi;
	uint32_t out[4];
	int rc;

	if (!argCount(3) || !handleAt(0, SL_KIND_BACKUP, &backup)) {
		return 0;
	}
	if (!wordsAt(2, &header)) {
		return fail(PrimErrBadArgument);
	}
	if (!rangeAt(1, 1, 1024, &pages)) {
		return fail(PrimErrBadArgument);
	}
	if (checkDestination(&header, 4)) {
		return 0;
	}
	memset(&bi, 0, sizeof bi);
	rc = sl_backup_step(backup, (int64_t)pages, &bi);
	sliceOver();
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	out[0] = saturated32(bi.remaining < 0 ? 0 : (uint64_t)bi.remaining);
	out[1] = saturated32(bi.pageCount < 0 ? 0 : (uint64_t)bi.pageCount);
	out[2] = saturated32(bi.elapsedUs);
	out[3] = 0;
	memcpy(header.base, out, sizeof out);
	return answerInteger(rc);
}

/*	SQLitePrimitives class>>primBlobOpen: db schema: s table: t column: c
		row: rowid writable: aBoolean
	<primitive: 'primitiveBlobOpen' module: 'SQLitePlugin' error: ec>
	s, t, c: bytes; rowid: an Integer in int64.  Answer a blob handle,
	SQLite's code (1 "no such column", no handle), -3, -4 (a surrogate in a
	name), -7. */
EXPORT(sqInt)
primitiveBlobOpen(void)
{
	int64_t db, rowid, result;
	Text names[3];
	char *c[3] = { NULL, NULL, NULL };
	int writable, k, rc = 0;

	if (!argCount(6) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!nameAt(1, &names[0]) || !nameAt(2, &names[1]) || !nameAt(3, &names[2])) {
		return fail(PrimErrBadArgument);
	}
	if (int64Of(arg(4), &rowid) != 1 || !booleanAt(5, &writable)) {
		return fail(PrimErrBadArgument);
	}
	for (k = 0; k < 3 && rc == 0; k++) {
		rc = cstringOf(&names[k], &c[k]);
	}
	if (rc == 0) {
		result = sl_blob_open(db, c[0], c[1], c[2], rowid, writable);
	} else {
		result = rc;
	}
	for (k = 0; k < 3; k++) {
		sl_free(c[k]);
	}
	sliceOver();
	return isMisuse(result) ? failEngine(result) : answerInteger(result);
}

/* blob read and write: blob at: offset ...: aByteArray at: index count: n */
static sqInt
blobIO(int writing)
{
	int64_t blob;
	sqInt offset, index, count;
	Units bytes;
	int rc;

	if (!argCount(5) || !handleAt(0, SL_KIND_BLOB, &blob)) {
		return 0;
	}
	if (!byteArrayOf(arg(2), &bytes)) {
		return fail(PrimErrBadArgument);
	}
	if (!smallIntegerAt(1, &offset) || !smallIntegerAt(3, &index) || !smallIntegerAt(4, &count)) {
		return fail(PrimErrBadArgument);
	}
	if (offset < 0 || index < 0 || count < 0 || (usqInt)index > bytes.units || (usqInt)count > bytes.units - (usqInt)index
	    || offset > INT32_MAX || count > INT32_MAX - offset) {
		return fail(PrimErrBadIndex);
	}
	if (!writing && interpreterProxy->isOopImmutable(bytes.oop)) {
		return fail(PrimErrNoModification);
	}
	rc = writing ? sl_blob_write(blob, (int64_t)offset, (const uint8_t *)bytes.base + index, (int64_t)count)
	             : sl_blob_read(blob, (int64_t)offset, (uint8_t *)bytes.base + index, (int64_t)count);
	sliceOver();
	return isMisuse(rc) ? failEngine(rc) : answerInteger(rc);
}

/*	SQLitePrimitives class>>primBlobRead: blob at: offset into: aByteArray
		at: index count: n
	<primitive: 'primitiveBlobRead' module: 'SQLitePlugin' error: ec>
	Read n bytes of the blob from offset into aByteArray (exactly; mutable)
	from index (0-based).  Ranges: index + n within aByteArray, offset + n
	at most INT_MAX (PrimErrBadIndex); past the end of the blob SQLite
	answers 1.  Answer sqlite3_blob_read's code (4 ABORT when the row
	changed: release the blob), or -7. */
EXPORT(sqInt)
primitiveBlobRead(void)
{
	return blobIO(0);
}

/*	SQLitePrimitives class>>primBlobWrite: blob at: offset from: aByteArray
		at: index count: n
	<primitive: 'primitiveBlobWrite' module: 'SQLitePlugin' error: ec>
	Write n bytes of aByteArray (exactly) from index into the blob at
	offset.  Answer sqlite3_blob_write's code (1 past the end: blobs cannot
	grow), or -7. */
EXPORT(sqInt)
primitiveBlobWrite(void)
{
	return blobIO(1);
}

/*	SQLitePrimitives class>>primBlobInfo: blob reopen: rowidOrNil
	<primitive: 'primitiveBlobInfo' module: 'SQLitePlugin' error: ec>
	Answer an Array of 2: the code of sqlite3_blob_reopen (0 when nil) and
	sqlite3_blob_bytes; or -7 (a reopen on a backup destination). */
EXPORT(sqInt)
primitiveBlobInfo(void)
{
	int64_t blob, rowid = 0, bytes = 0;
	sqInt result;
	int reopen, reopenCode = 0, rc;

	if (!argCount(2) || !handleAt(0, SL_KIND_BLOB, &blob)) {
		return 0;
	}
	reopen = arg(1) != interpreterProxy->nilObject();
	if (reopen && int64Of(arg(1), &rowid) != 1) {
		return fail(PrimErrBadArgument);
	}
	/* the answer first: a reopen changes the blob (a failed one aborts it),
	   so it must not run again when a retry follows a failed allocation
	   (R12); instantiate runs no GC, so the oop stays valid */
	if (!(result = instantiate(interpreterProxy->classArray(), 2))) {
		return failAllocation();
	}
	rc = sl_blob_info(blob, reopen, rowid, &reopenCode, &bytes);
	sliceOver();
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	if (rc != 0) {
		return answerInteger(rc);
	}
	putInteger(result, 0, reopenCode);
	putInteger(result, 1, bytes);
	return answer(result);
}

/*	SQLitePrimitives class>>primSerialize: db schema: name
	<primitive: 'primitiveSerialize' module: 'SQLitePlugin' error: ec>
	Answer a new ByteArray with the image of the schema (sqlite3_serialize),
	SQLite's code (1 no such schema, 7 no memory), -4 or -7; fail with
	PrimErrNoMemory when the ByteArray cannot be allocated (a retry
	serializes again). */
EXPORT(sqInt)
primitiveSerialize(void)
{
	int64_t db;
	Text name;
	char *cname = NULL;
	sl_bytes b;
	int rc;

	if (!argCount(2) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!nameAt(1, &name)) {
		return fail(PrimErrBadArgument);
	}
	if ((rc = cstringOf(&name, &cname)) != 0) {
		sl_free(cname);
		return answerInteger(rc);
	}
	rc = sl_serialize(db, cname, &b);
	sl_free(cname);
	sliceOver();
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	return rc != 0 ? answerInteger(rc) : answerBytes(&b);
}

/*	SQLitePrimitives class>>primDeserialize: db schema: name from: aByteArray
		readOnly: aBoolean
	<primitive: 'primitiveDeserialize' module: 'SQLitePlugin' error: ec>
	Replace the schema by a copy of aByteArray (exactly) in memory.  Answer
	sqlite3_deserialize's code, -4 or -7. */
EXPORT(sqInt)
primitiveDeserialize(void)
{
	int64_t db;
	Text name;
	Units bytes;
	char *cname = NULL;
	int readOnly, rc;

	if (!argCount(4) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!nameAt(1, &name) || !byteArrayOf(arg(2), &bytes)) {
		return fail(PrimErrBadArgument);
	}
	if (!booleanAt(3, &readOnly)) {
		return fail(PrimErrBadArgument);
	}
	if ((rc = cstringOf(&name, &cname)) != 0) {
		sl_free(cname);
		return answerInteger(rc);
	}
	rc = sl_deserialize(db, cname, bytes.base, bytes.units, readOnly);
	sl_free(cname);
	sliceOver();
	return isMisuse(rc) ? failEngine(rc) : answerInteger(rc);
}


/*** Sessions and changesets ***/

/*	SQLitePrimitives class>>primSessionCreate: db schema: name
	<primitive: 'primitiveSessionCreate' module: 'SQLitePlugin' error: ec>
	Answer a session handle (its parent is db), SQLite's code, -3, -4, -7. */
EXPORT(sqInt)
primitiveSessionCreate(void)
{
	int64_t db, result;
	Text name;
	char *cname = NULL;
	int rc;

	if (!argCount(2) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	if (!nameAt(1, &name)) {
		return fail(PrimErrBadArgument);
	}
	if ((rc = cstringOf(&name, &cname)) != 0) {
		sl_free(cname);
		return answerInteger(rc);
	}
	result = sl_session_create(db, cname);
	sl_free(cname);
	sliceOver();
	return isMisuse(result) ? failEngine(result) : answerInteger(result);
}

/*	SQLitePrimitives class>>primSessionAttach: session table: nameOrNil
	<primitive: 'primitiveSessionAttach' module: 'SQLitePlugin' error: ec>
	Answer sqlite3session_attach's code (nil: every table), or -4. */
EXPORT(sqInt)
primitiveSessionAttach(void)
{
	int64_t session;
	Text name;
	char *cname = NULL;
	int rc;

	if (!argCount(2) || !handleAt(0, SL_KIND_SESSION, &session)) {
		return 0;
	}
	if (!nameOrNilAt(1, &name)) {
		return fail(PrimErrBadArgument);
	}
	if (name.u.oop != interpreterProxy->nilObject() && (rc = cstringOf(&name, &cname)) != 0) {
		sl_free(cname);
		return answerInteger(rc);
	}
	rc = sl_session_attach(session, cname);
	sl_free(cname);
	sliceOver();
	return isMisuse(rc) ? failEngine(rc) : answerInteger(rc);
}

/*	SQLitePrimitives class>>primSessionConfig: session enable: e indirect: i
	<primitive: 'primitiveSessionConfig' module: 'SQLitePlugin' error: ec>
	e, i: -1 query, 0, 1.  Answer an Array of 5: enabled, indirect, isempty
	(Booleans), memory used, changeset size. */
EXPORT(sqInt)
primitiveSessionConfig(void)
{
	int64_t session;
	sqInt enable, indirect, result;
	sl_session_info si;
	int rc;

	if (!argCount(3) || !handleAt(0, SL_KIND_SESSION, &session)) {
		return 0;
	}
	if (!rangeAt(1, -1, 1, &enable) || !rangeAt(2, -1, 1, &indirect)) {
		return fail(PrimErrBadArgument);
	}
	rc = sl_session_config(session, (int)enable, (int)indirect, &si);
	sliceOver();
	if (rc != 0) {
		return isMisuse(rc) ? failEngine(rc) : answerInteger(rc);
	}
	if (!(result = instantiate(interpreterProxy->classArray(), 5))) {
		return failAllocation();
	}
	put(result, 0, booleanObject(si.enabled));
	put(result, 1, booleanObject(si.indirect));
	put(result, 2, booleanObject(si.isEmpty));
	putInteger(result, 3, si.memoryUsed);
	putInteger(result, 4, si.changesetSize);
	return answer(result);
}

/*	SQLitePrimitives class>>primSessionChangeset: session patchset: aBoolean
	<primitive: 'primitiveSessionChangeset' module: 'SQLitePlugin' error: ec>
	Answer a new ByteArray (the changeset, or the patchset), SQLite's code,
	or -7; PrimErrNoMemory as serialize. */
EXPORT(sqInt)
primitiveSessionChangeset(void)
{
	int64_t session;
	sl_bytes b;
	int patchset, rc;

	if (!argCount(2) || !handleAt(0, SL_KIND_SESSION, &session)) {
		return 0;
	}
	if (!booleanAt(1, &patchset)) {
		return fail(PrimErrBadArgument);
	}
	memset(&b, 0, sizeof b);
	rc = sl_session_changeset(session, patchset, &b);
	sliceOver();
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	return rc != 0 ? answerInteger(rc) : answerBytes(&b);
}

/*	SQLitePrimitives class>>primChangesetInvert: aByteArray
	<primitive: 'primitiveChangesetInvert' module: 'SQLitePlugin' error: ec>
	Answer a new ByteArray, or SQLite's code (a patchset: 11). */
EXPORT(sqInt)
primitiveChangesetInvert(void)
{
	Units bytes;
	sl_bytes b;
	int rc;

	if (!argCount(1)) {
		return 0;
	}
	if (!byteArrayOf(arg(0), &bytes)) {
		return fail(PrimErrBadArgument);
	}
	memset(&b, 0, sizeof b);
	rc = sl_changeset_invert(bytes.base, bytes.units, &b);
	sliceOver();
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	return rc != 0 ? answerInteger(rc) : answerBytes(&b);
}

/*	SQLitePrimitives class>>primChangesetCombine: anArray patchset: aBoolean
	<primitive: 'primitiveChangesetCombine' module: 'SQLitePlugin' error: ec>
	anArray: an Array of ByteArrays (exactly; else PrimErrBadArgument), all
	changesets, or all patchsets with true.  Answer a new ByteArray (a
	changegroup of them in one call), or SQLite's code.  Accessor depth 1. */
EXPORT(sqInt)
primitiveChangesetCombine(void)
{
	sqInt inputs;
	sl_bytes *in = NULL, b;
	size_t n, k;
	int patchset, rc;

	if (!argCount(2)) {
		return 0;
	}
	inputs = arg(0);
	if (!isArray(inputs)) {
		return fail(PrimErrBadArgument);
	}
	n = (size_t)interpreterProxy->slotSizeOf(inputs);
	for (k = 0; k < n; k++) {
		Units u;

		if (!byteArrayOf(interpreterProxy->fetchPointerofObject((sqInt)k, inputs), &u)) {
			return fail(PrimErrBadArgument);
		}
	}
	if (!booleanAt(1, &patchset)) {
		return fail(PrimErrBadArgument);
	}
	if (n != 0 && (in = sl_alloc(n * sizeof *in)) == NULL) {
		return answerInteger(SL_SQLITE_NOMEM);
	}
	for (k = 0; k < n; k++) {
		Units u;

		byteArrayOf(interpreterProxy->fetchPointerofObject((sqInt)k, inputs), &u);
		in[k].p = u.base;
		in[k].n = u.units;
		in[k].owned = NULL;
	}
	memset(&b, 0, sizeof b);
	rc = sl_changeset_combine(in, n, patchset, &b);
	sl_free(in);
	sliceOver();
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	return rc != 0 ? answerInteger(rc) : answerBytes(&b);
}

/* The operations of a change, as Strings (SL_OP_*) */
static const char *const operationNames[] = { NULL, "insert", "update", "delete" };

/* What one decode pass builds (the sink of sl_changeset_decode): pass 1
   counts (changes 0), pass 2 stores into changes */
typedef struct {
	sqInt changes;
	size_t count, stored;
	sqInt wideClass;
} DecodeSink;

/* An Array of the n values whose bit is set in present, or nil */
static sqInt
valuesArray(const sl_value *values, const uint8_t *present, uint32_t n, int bit, sqInt wideClass)
{
	sqInt array = instantiate(interpreterProxy->classArray(), n);
	uint32_t k;

	for (k = 0; array && k < n; k++) {
		sqInt oop = interpreterProxy->nilObject();

		if ((present[k] & bit) && !(oop = valueObject(&values[k], wideClass))) {
			return 0;
		}
		put(array, k, oop);
	}
	return array;
}

static int
decodeSink(void *ctx, const sl_change *ch)
{
	DecodeSink *x = ctx;
	sqInt change, table, op, before, after, bits;

	if (!x->changes) {
		x->count++;
		return 0;
	}
	if (x->stored >= x->count) {
		return 1;
	}
	before = after = interpreterProxy->nilObject();
	if (!(change = instantiate(interpreterProxy->classArray(), 6))
	    || !(table = textObject(ch->table, ch->tableBytes, x->wideClass))
	    || !(op = stringObject(ch->op >= SL_OP_INSERT && ch->op <= SL_OP_DELETE ? operationNames[ch->op] : ""))
	    || (ch->op != SL_OP_INSERT
	        && !(before = valuesArray(ch->oldValues, ch->present, ch->ncols, SL_VALUE_OLD, x->wideClass)))
	    || (ch->op != SL_OP_DELETE
	        && !(after = valuesArray(ch->newValues, ch->present, ch->ncols, SL_VALUE_NEW, x->wideClass)))
	    || !(bits = bytesObject(interpreterProxy->classByteArray(), ch->present, ch->ncols))) {
		return 1;
	}
	put(change, 0, table);
	put(change, 1, op);
	put(change, 2, booleanObject(ch->indirect));
	put(change, 3, before);
	put(change, 4, after);
	put(change, 5, bits);
	put(x->changes, (sqInt)x->stored++, change);
	return 0;
}

/*	SQLitePrimitives class>>primChangesetDecode: aByteArray wide: wideProto
	<primitive: 'primitiveChangesetDecode' module: 'SQLitePlugin' error: ec>
	Answer an Array of the changes of the changeset or patchset, each an
	Array of 6: the table name, the operation ('insert', 'update' or
	'delete'), indirect (a Boolean), the old values (an Array, or nil for an
	insert), the new values (an Array, or nil for a delete), and a ByteArray
	with one byte per column (bit0 old value present, bit1 new value
	present); or SQLite's code (a corrupt changeset: 11).  wideProto as for
	primStep:.  Fails with PrimErrNoMemory when the answer does not fit (a
	retry decodes again: stateless). */
EXPORT(sqInt)
primitiveChangesetDecode(void)
{
	Units bytes;
	sqInt wideClass;
	DecodeSink x;
	int rc;

	if (!argCount(2)) {
		return 0;
	}
	if (!byteArrayOf(arg(0), &bytes) || !wideProtoAt(1, &wideClass)) {
		return fail(PrimErrBadArgument);
	}
	memset(&x, 0, sizeof x);
	x.wideClass = wideClass;
	rc = sl_changeset_decode(bytes.base, bytes.units, decodeSink, &x);
	if (rc == 0) {
		if (!(x.changes = instantiate(interpreterProxy->classArray(), x.count))) {
			sliceOver();
			return failAllocation();
		}
		rc = sl_changeset_decode(bytes.base, bytes.units, decodeSink, &x);
	}
	sliceOver();
	if (rc == SL_E_NOMEM) {
		return failAllocation();
	}
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	if (rc != 0) {
		return answerInteger(rc);
	}
	return x.stored == x.count ? answer(x.changes) : fail(PrimErrGenericFailure);
}

/* What one apply builds (the conflict log of sl_changeset_apply) */
typedef struct {
	sqInt log;
	size_t slots, stored;
} ApplyLog;

static int
applyLog(void *ctx, int type, int op, const char *table, size_t tableBytes)
{
	ApplyLog *x = ctx;
	sqInt entry, name, operation;

	if (x->stored >= x->slots) {
		return 1;
	}
	operation = interpreterProxy->nilObject();
	if (!(entry = instantiate(interpreterProxy->classArray(), 3))
	    || !(name = textObject(table, tableBytes, 0))
	    || (op >= SL_OP_INSERT && op <= SL_OP_DELETE && !(operation = stringObject(operationNames[op])))) {
		return 2;
	}
	putInteger(entry, 0, type);
	put(entry, 1, operation);
	put(entry, 2, name);
	put(x->log, (sqInt)x->stored++, entry);
	return 0;
}

/*	SQLitePrimitives class>>primChangesetApply: db changeset: aByteArray
		tables: namesOrNil policy: policyBytes flags: flags limits: limitsWords
		log: logArray header: headerWords
	<primitive: 'primitiveChangesetApply' module: 'SQLitePlugin' error: ec>
	aByteArray: the changeset (exactly a ByteArray).  namesOrNil: nil (every
	table) or an Array of names (bytes; #() selects none).  policyBytes: a ByteArray of at
	least 6: [t] for the conflict type t = 1 DATA, 2 NOTFOUND, 3 CONFLICT, 4
	CONSTRAINT, 5 FOREIGN_KEY: 0 OMIT, 1 REPLACE (DATA and CONFLICT only), 2
	ABORT.  flags: bit0 NOSAVEPOINT, bit1 INVERT, bit2 IGNORENOOP, bit3
	FKNOACTION.  limitsWords: as step's, [2] the timeout ms, [4..7] 0.
	logArray: a mutable Array (possibly empty) that receives an entry
	{ conflict type. operation ('insert', 'update', 'delete', or nil for a
	FOREIGN_KEY conflict). table name } per conflict while it has room.
	headerWords (a mutable WordArray, >= 6 units, written at return): [0]
	conflicts seen, [1] entries logged, [2] elapsed us, [3] flags (bit0 the
	log was full, bit1 an entry could not be allocated, bit2 the deadline
	fired), [4] autocommit before, [5] after.  logArray and headerWords
	differ from the other arguments.  Answer sqlite3changeset_apply_v2's
	code (0; 4 when the policy aborted), -1 TIMEOUT, -4 (a surrogate in a
	name), -7.  Accessor depth 1. */
EXPORT(sqInt)
primitiveChangesetApply(void)
{
	int64_t db;
	Units changeset, policy, limits, header;
	sqInt names, flags, log;
	uint32_t lim[8], out[6];
	uint8_t pol[6];
	size_t count = 0, k;
	char **tables = NULL;
	ApplyLog x;
	sl_apply_result r;
	int rc = 0, t;

	if (!argCount(8) || !handleAt(0, SL_KIND_CONNECTION, &db)) {
		return 0;
	}
	names = arg(2);
	log = arg(6);
	if (!byteArrayOf(arg(1), &changeset) || !byteArrayOf(arg(3), &policy) || policy.units < 6
	    || !wordsAt(5, &limits) || limits.units < 8 || !isArray(log) || !wordsAt(7, &header)) {
		return fail(PrimErrBadArgument);
	}
	/* R8: the log and the header differ from every other argument */
	if (log == header.oop || log == changeset.oop || log == names || log == policy.oop || log == limits.oop
	    || header.oop == changeset.oop || header.oop == names || header.oop == policy.oop
	    || header.oop == limits.oop) {
		return fail(PrimErrBadArgument);
	}
	if (names != interpreterProxy->nilObject()) {
		if (!isArray(names)) {
			return fail(PrimErrBadArgument);
		}
		count = (size_t)interpreterProxy->slotSizeOf(names);
		for (k = 0; k < count; k++) {
			Text name;

			if (!textOf(interpreterProxy->fetchPointerofObject((sqInt)k, names), &name) || name.zero) {
				return fail(PrimErrBadArgument);
			}
		}
	}
	memcpy(pol, policy.base, sizeof pol);
	memcpy(lim, limits.base, sizeof lim);
	if (!rangeAt(4, 0, SL_APPLY_ALL, &flags) || lim[4] != 0 || lim[5] != 0 || lim[6] != 0 || lim[7] != 0) {
		return fail(PrimErrBadArgument);
	}
	for (t = 1; t <= 5; t++) {
		if (pol[t] > SL_POLICY_ABORT
		    || (pol[t] == SL_POLICY_REPLACE && t != SL_CONFLICT_DATA && t != SL_CONFLICT_CONFLICT)) {
			return fail(PrimErrBadArgument);
		}
	}
	if (interpreterProxy->isOopImmutable(log) || interpreterProxy->isOopImmutable(header.oop)) {
		return fail(PrimErrNoModification);
	}
	if (header.units < 6) {
		return fail(PrimErrBadArgument);
	}
	memset(&r, 0, sizeof r);
	if (names != interpreterProxy->nilObject()) {
		/* never NULL for an Array, even an empty one: NULL means every
		   table, and #() selects none (the engine's filter then refuses
		   every table) */
		if ((tables = sl_alloc(count != 0 ? count * sizeof *tables : 1)) == NULL) {
			return answerInteger(SL_SQLITE_NOMEM);
		}
		memset(tables, 0, count != 0 ? count * sizeof *tables : 1);
		for (k = 0; k < count && rc == 0; k++) {
			Text name;

			textOf(interpreterProxy->fetchPointerofObject((sqInt)k, names), &name);
			rc = cstringOf(&name, &tables[k]);
		}
	}
	if (rc == 0) {
		x.log = log;
		x.slots = (size_t)interpreterProxy->slotSizeOf(log);
		x.stored = 0;
		rc = sl_changeset_apply(db, changeset.base, changeset.units, (const char *const *)tables, count, pol,
		                        (uint32_t)flags, lim[2], applyLog, &x, &r);
	}
	for (k = 0; tables != NULL && k < count; k++) {
		sl_free(tables[k]);
	}
	sl_free(tables);
	sliceOver();
	if (isMisuse(rc)) {
		return failEngine(rc);
	}
	if (interpreterProxy->failed()) {
		interpreterProxy->primitiveFailFor(0);   /* an entry could not be allocated: logging stopped (R11) */
	}
	out[0] = saturated32(r.conflicts);
	out[1] = saturated32(r.logged);
	out[2] = saturated32(r.elapsedUs);
	out[3] = r.flags;
	out[4] = (uint32_t)r.autocommitBefore;
	out[5] = (uint32_t)r.autocommitAfter;
	memcpy(header.base, out, sizeof out);
	return answerInteger(rc);
}


/*** Text helpers ***/

/*	SQLitePrimitives class>>primUtf8Encode: aString
	<primitive: 'primitiveUtf8Encode' module: 'SQLitePlugin' error: ec>
	aString: a ByteString or ByteSymbol (Latin-1), a WideString or
	WideSymbol (code points).  Answer a new ByteArray of its UTF-8, or -4
	BAD_VALUE for a surrogate or a value above 16r10FFFF. */
EXPORT(sqInt)
primitiveUtf8Encode(void)
{
	Text t;
	sqInt result;
	size_t bytes;

	if (!argCount(1)) {
		return 0;
	}
	if (!textOf(arg(0), &t) || t.isByteArray) {
		return fail(PrimErrBadArgument);
	}
	if (t.enc == SL_ENC_UTF32) {
		size_t bad = 0;
		int64_t size = sl_utf8_size_wide(t.u.base, t.u.units, &bad);

		if (size < 0) {
			return answerInteger(SL_BAD_VALUE);
		}
		bytes = (size_t)size;
	} else {
		bytes = sl_utf8_size_latin1(t.u.base, t.u.units);
	}
	if (!(result = instantiate(interpreterProxy->classByteArray(), bytes))) {
		return failAllocation();
	}
	if (t.enc == SL_ENC_UTF32) {
		sl_utf8_encode_wide(t.u.base, t.u.units, interpreterProxy->firstIndexableField(result));
	} else {
		sl_utf8_encode_latin1(t.u.base, t.u.units, interpreterProxy->firstIndexableField(result));
	}
	return answer(result);
}

/*	SQLitePrimitives class>>primUtf8Count: aByteArray from: a to: b
	<primitive: 'primitiveUtf8Count' module: 'SQLitePlugin' error: ec>
	Answer the characters of aByteArray[a, b) (0-based) as the decoder
	counts them (a valid sequence, or one invalid byte, is one character);
	PrimErrBadIndex unless 0 <= a <= b <= size. */
EXPORT(sqInt)
primitiveUtf8Count(void)
{
	Units bytes;
	sqInt a, b;

	if (!argCount(3)) {
		return 0;
	}
	if (!byteArrayOf(arg(0), &bytes)) {
		return fail(PrimErrBadArgument);
	}
	if (!smallIntegerAt(1, &a) || !smallIntegerAt(2, &b)) {
		return fail(PrimErrBadArgument);
	}
	if (a < 0 || a > b || (usqInt)b > bytes.units) {
		return fail(PrimErrBadIndex);
	}
	return answerInteger((int64_t)sl_utf8_count(bytes.base, bytes.units, (size_t)a, (size_t)b));
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "SQLitePlugin";
void* SQLitePlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveBackupInit\000\000", (void*)primitiveBackupInit},
	{(void*)_m, "primitiveBackupStep\000\000", (void*)primitiveBackupStep},
	{(void*)_m, "primitiveBind\000\001", (void*)primitiveBind},
	{(void*)_m, "primitiveBlobInfo\000\000", (void*)primitiveBlobInfo},
	{(void*)_m, "primitiveBlobOpen\000\000", (void*)primitiveBlobOpen},
	{(void*)_m, "primitiveBlobRead\000\000", (void*)primitiveBlobRead},
	{(void*)_m, "primitiveBlobWrite\000\000", (void*)primitiveBlobWrite},
	{(void*)_m, "primitiveCallbackClose\000\000", (void*)primitiveCallbackClose},
	{(void*)_m, "primitiveCallbackInfo\000\000", (void*)primitiveCallbackInfo},
	{(void*)_m, "primitiveCallbackResume\000\002", (void*)primitiveCallbackResume},
	{(void*)_m, "primitiveChangesetApply\000\001", (void*)primitiveChangesetApply},
	{(void*)_m, "primitiveChangesetCombine\000\001", (void*)primitiveChangesetCombine},
	{(void*)_m, "primitiveChangesetDecode\000\000", (void*)primitiveChangesetDecode},
	{(void*)_m, "primitiveChangesetInvert\000\000", (void*)primitiveChangesetInvert},
	{(void*)_m, "primitiveConnectionInfo\000\000", (void*)primitiveConnectionInfo},
	{(void*)_m, "primitiveCreateCollation\000\000", (void*)primitiveCreateCollation},
	{(void*)_m, "primitiveCreateFunction\000\000", (void*)primitiveCreateFunction},
	{(void*)_m, "primitiveDbConfig\000\000", (void*)primitiveDbConfig},
	{(void*)_m, "primitiveDeserialize\000\000", (void*)primitiveDeserialize},
	{(void*)_m, "primitiveErrorString\000\000", (void*)primitiveErrorString},
	{(void*)_m, "primitiveInfo\000\000", (void*)primitiveInfo},
	{(void*)_m, "primitiveLastError\000\000", (void*)primitiveLastError},
	{(void*)_m, "primitiveOpen\000\000", (void*)primitiveOpen},
	{(void*)_m, "primitivePrepare\000\002", (void*)primitivePrepare},
	{(void*)_m, "primitiveRelease\000\000", (void*)primitiveRelease},
	{(void*)_m, "primitiveReleaseAll\000\000", (void*)primitiveReleaseAll},
	{(void*)_m, "primitiveReset\000\000", (void*)primitiveReset},
	{(void*)_m, "primitiveSerialize\000\000", (void*)primitiveSerialize},
	{(void*)_m, "primitiveSessionAttach\000\000", (void*)primitiveSessionAttach},
	{(void*)_m, "primitiveSessionChangeset\000\000", (void*)primitiveSessionChangeset},
	{(void*)_m, "primitiveSessionConfig\000\000", (void*)primitiveSessionConfig},
	{(void*)_m, "primitiveSessionCreate\000\000", (void*)primitiveSessionCreate},
	{(void*)_m, "primitiveSetAuthorizer\000\000", (void*)primitiveSetAuthorizer},
	{(void*)_m, "primitiveSetHeapLimit\000\000", (void*)primitiveSetHeapLimit},
	{(void*)_m, "primitiveSetLimit\000\000", (void*)primitiveSetLimit},
	{(void*)_m, "primitiveSetProgress\000\000", (void*)primitiveSetProgress},
	{(void*)_m, "primitiveStatementInfo\000\000", (void*)primitiveStatementInfo},
	{(void*)_m, "primitiveStatistics\000\000", (void*)primitiveStatistics},
	{(void*)_m, "primitiveStep\000\002", (void*)primitiveStep},
	{(void*)_m, "primitiveUtf8Count\000\000", (void*)primitiveUtf8Count},
	{(void*)_m, "primitiveUtf8Encode\000\000", (void*)primitiveUtf8Encode},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* ifdef SQUEAK_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveBackupInitAccessorDepth = 0;
EXPORT(signed char) primitiveBackupStepAccessorDepth = 0;
EXPORT(signed char) primitiveBindAccessorDepth = 1;
EXPORT(signed char) primitiveBlobInfoAccessorDepth = 0;
EXPORT(signed char) primitiveBlobOpenAccessorDepth = 0;
EXPORT(signed char) primitiveBlobReadAccessorDepth = 0;
EXPORT(signed char) primitiveBlobWriteAccessorDepth = 0;
EXPORT(signed char) primitiveCallbackCloseAccessorDepth = 0;
EXPORT(signed char) primitiveCallbackInfoAccessorDepth = 0;
EXPORT(signed char) primitiveCallbackResumeAccessorDepth = 2;
EXPORT(signed char) primitiveChangesetApplyAccessorDepth = 1;
EXPORT(signed char) primitiveChangesetCombineAccessorDepth = 1;
EXPORT(signed char) primitiveChangesetDecodeAccessorDepth = 0;
EXPORT(signed char) primitiveChangesetInvertAccessorDepth = 0;
EXPORT(signed char) primitiveConnectionInfoAccessorDepth = 0;
EXPORT(signed char) primitiveCreateCollationAccessorDepth = 0;
EXPORT(signed char) primitiveCreateFunctionAccessorDepth = 0;
EXPORT(signed char) primitiveDbConfigAccessorDepth = 0;
EXPORT(signed char) primitiveDeserializeAccessorDepth = 0;
EXPORT(signed char) primitiveErrorStringAccessorDepth = 0;
EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitiveLastErrorAccessorDepth = 0;
EXPORT(signed char) primitiveOpenAccessorDepth = 0;
EXPORT(signed char) primitivePrepareAccessorDepth = 2;
EXPORT(signed char) primitiveReleaseAccessorDepth = 0;
EXPORT(signed char) primitiveReleaseAllAccessorDepth = 0;
EXPORT(signed char) primitiveResetAccessorDepth = 0;
EXPORT(signed char) primitiveSerializeAccessorDepth = 0;
EXPORT(signed char) primitiveSessionAttachAccessorDepth = 0;
EXPORT(signed char) primitiveSessionChangesetAccessorDepth = 0;
EXPORT(signed char) primitiveSessionConfigAccessorDepth = 0;
EXPORT(signed char) primitiveSessionCreateAccessorDepth = 0;
EXPORT(signed char) primitiveSetAuthorizerAccessorDepth = 0;
EXPORT(signed char) primitiveSetHeapLimitAccessorDepth = 0;
EXPORT(signed char) primitiveSetLimitAccessorDepth = 0;
EXPORT(signed char) primitiveSetProgressAccessorDepth = 0;
EXPORT(signed char) primitiveStatementInfoAccessorDepth = 0;
EXPORT(signed char) primitiveStatisticsAccessorDepth = 0;
EXPORT(signed char) primitiveStepAccessorDepth = 2;
EXPORT(signed char) primitiveUtf8CountAccessorDepth = 0;
EXPORT(signed char) primitiveUtf8EncodeAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
