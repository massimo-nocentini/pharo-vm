/* PCRE2Plugin.c -- the VM side of the PCRE2Plugin: the module functions and
 * the primitives of the package PCRE2 (the Smalltalk repository pcre2.st),
 * which call the engine (src/engine/pc*.c: PCRE2 10.49, the 8-bit library
 * for ByteStrings and ByteArrays, the 32-bit library for WideStrings, both
 * matched in place) through pcEngine.h.  This is the only file of the plugin
 * that includes VM headers, and it never includes a PCRE2 header.
 *
 * This revision has primitiveInfo only; the compile, scan, substitute and
 * small primitives follow (docs/PCRE2.md, "Primitive contract").
 *
 * Allocation and GC: primitiveInfo allocates its answer only through
 * instantiateClassindexableSize, which never runs a GC (when eden is full,
 * Spur schedules a scavenge and allocates in old space), after reading
 * everything it needs; pointers are stored by storePointerofObjectwithValue
 * into the answer only.  An allocation that answers 0 fails the primitive
 * with PrimErrNoMemory.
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

_Static_assert(sizeof(sqInt) == 8, "PCRE2Plugin: the answers hold SmallIntegers above 2^30 (docs/PCRE2.md)");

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
EXPORT(sqInt) primitiveInfo(void);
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

static void
putInteger(sqInt array, sqInt index0, uint64_t value)
{
	put(array, index0, interpreterProxy->integerObjectOf((sqInt)value));
}

static sqInt
failNoMemory(void)
{
	return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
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
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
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

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "PCRE2Plugin";
void* PCRE2Plugin_exports[][3] = {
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
