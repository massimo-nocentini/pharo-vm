/* SQLitePlugin.c -- the VM side of the SQLitePlugin: the module functions and
 * the primitives of the package SQLite (the Smalltalk repository sqlite.st),
 * which call the engine (src/engine/sl*.c: SQLite 3.54.1, single-threaded,
 * with FTS5, R*Tree, the math functions and the session extension) through
 * slEngine.h.  This is the only file of the plugin that includes VM headers,
 * and it never includes sqlite3.h.
 *
 * Work package 1 has primitiveInfo only; the other 33 primitives of SPEC
 * 3.10, with the contract checks of SPEC 3.2 in their order, come with work
 * package 6.
 *
 * Allocation and GC: answers are built with instantiateClassindexableSize,
 * which never runs a GC (when eden is full, Spur schedules a scavenge and
 * allocates in old space), so every oop stays valid during the call; values
 * are stored with storePointerofObjectwithValue.  After every allocation the
 * glue reads failed() (rule R11): instantiate can set a failure code and
 * answer 0, and then the primitive fails with that code, never answers.  An
 * allocation that answers 0 without a code fails with PrimErrNoMemory.
 *
 * Natively it is the shared library libSQLitePlugin.so (.dylib, .dll), whose
 * module functions, primitives and primitiveXAccessorDepth variables the VM
 * finds with dlsym: this target keeps the default visibility, while SQLite
 * (a hidden static library) and the engine (SL_API) export nothing.  In the
 * Emscripten VM it is a builtin plugin (SQUEAK_BUILTIN_PLUGIN): every function
 * is static and the VM finds them through SQLitePlugin_exports, whose rows
 * cmake/emscripten/genPrimitiveTable.cmake parses line by line (keep the
 * layout: a tab, then {(void*)_m, "name\000\ddd", (void*)fn},).
 */

#include <stdint.h>
#include <string.h>
#include <time.h>

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */

#include "slEngine.h"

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
EXPORT(sqInt) primitiveInfo(void);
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
EXPORT(sqInt)
initialiseModule(void)
{
	return sl_init(loadSeed(), hostOfBuild()) == 0;
}

EXPORT(sqInt)
shutdownModule(void)
{
	sl_shutdown();
	return 1;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
	    && interpreterProxy->minorVersion() >= VM_PROXY_MINOR;
}


/*** Failures ***/

#define SMALLINTEGER_MAX ((((sqInt)1) << 60) - 1)
#define SMALLINTEGER_MIN (-(((sqInt)1) << 60))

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


/*** Answers ***/

/* A new instance of cls with size slots or bytes, or 0 (then failAllocation) */
static sqInt
instantiate(sqInt cls, size_t size)
{
	sqInt oop = interpreterProxy->instantiateClassindexableSize(cls, (sqInt)size);

	return interpreterProxy->failed() ? 0 : oop;
}

/* A new ByteString holding the C string s (ASCII here: versions, names), or 0 */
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

/* value as a SmallInteger, saturated at the SmallInteger range */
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


/*** The primitives ***/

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
	sqInt answer, options, caps, atOpen, oops[7];
	int i;

	if (interpreterProxy->methodArgumentCount() != 0) {
		return fail(PrimErrBadNumArgs);
	}
	sl_info(&info);
	strings[0] = info.pluginVersion;
	strings[1] = info.sqliteVersion;
	strings[2] = info.sourceId;
	strings[3] = info.platform;
	strings[4] = info.host;
	strings[5] = info.persistence;
	strings[6] = info.defaultVfs;
	if (!(answer = instantiate(interpreterProxy->classArray(), SL_INFO_SLOTS))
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
	putInteger(answer, 0, info.protocol);
	put(answer, 1, oops[0]);
	put(answer, 2, oops[1]);
	put(answer, 3, oops[2]);
	put(answer, 4, oops[3]);
	put(answer, 5, oops[4]);
	put(answer, 6, oops[5]);
	putInteger(answer, 7, info.threadsafe);
	put(answer, 8, options);
	putInteger(answer, 9, info.progressPeriod);
	putInteger(answer, 10, info.defaultRows);
	putInteger(answer, 11, info.maxRows);
	putInteger(answer, 12, (int64_t)info.defaultByteCap);
	putInteger(answer, 13, info.timeSliceMs);
	putInteger(answer, 14, info.heapCap);
	putInteger(answer, 15, info.heapLimit);
	put(answer, 16, caps);
	put(answer, 17, atOpen);
	putInteger(answer, 18, (int64_t)info.maxHandles);
	put(answer, 19, oops[6]);
	return interpreterProxy->methodReturnValue(answer);
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "SQLitePlugin";
void* SQLitePlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveInfo\000\000", (void*)primitiveInfo},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* ifdef SQUEAK_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveInfoAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
