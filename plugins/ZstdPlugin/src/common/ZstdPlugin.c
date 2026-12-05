/* ZstdPlugin.c -- zstd 1.6.0 compression for the image (cmake/zstd.cmake),
 * the first user of the asynchronous jobs of the VM core
 * (include/pharovm/asyncJobs.h).  Protocol 1, 'ZstdPlugin 1.0'.
 *
 * Natively it is the shared library libZstdPlugin, which links
 * libPharoVMCore for the async_* functions (a VM without them does not load
 * it: RTLD_NOW) and zstd statically and hidden (it exports no ZSTD_ symbol);
 * in the Emscripten VM it is a builtin plugin (SQUEAK_BUILTIN_PLUGIN), whose
 * exports table cmake/emscripten/genPrimitiveTable.cmake parses line by line
 * (keep the layout: a tab, then {(void*)_m, "name\000\ddd", (void*)fn},).
 *
 * Primitives (receiver: ZstdPrimitives class):
 *   primitiveInfo    an Array: protocol, version string, ZSTD_versionNumber()
 *                    (10600), min level, max level, default level, max
 *                    workers (0 on Emscripten), held bytes, the budget of
 *                    held bytes, open streams, the largest synchronous
 *                    input, the step unit
 * Failures: PrimErrBadNumArgs, PrimErrNoMemory.
 *
 * The owner of the plugin's jobs is made in initialiseModule (which fails
 * on a VM whose asynchronous jobs have another protocol) and shut down in
 * shutdownModule.
 */

#include <stdint.h>
#include <stdlib.h>

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */
#include "pharovm/asyncJobs.h"	/* before EXPORT is redefined below */

#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

#define VERSION "ZstdPlugin 1.0"
#define PROTOCOL 1
#define INFO_SLOTS 12

#ifdef __EMSCRIPTEN__
# define STEP_UNIT ((int64_t)256 * 1024)
# define BUDGET ((int64_t)256 * 1024 * 1024)
#else
# define STEP_UNIT ((int64_t)1024 * 1024)
# define BUDGET ((int64_t)2 * 1024 * 1024 * 1024)
#endif
#define SYNC_MAX ((int64_t)256 * 1024)

static struct VirtualMachine *interpreterProxy;
static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"ZstdPlugin (i)";
#else
	"ZstdPlugin (e)";
#endif
static AsyncOwner *owner;

EXPORT(const char*) getModuleName(void);
EXPORT(sqInt) initialiseModule(void);
EXPORT(sqInt) primitiveInfo(void);
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter);
EXPORT(sqInt) shutdownModule(void);


/*** The module ***/

EXPORT(const char*)
getModuleName(void)
{
	return moduleName;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
	    && interpreterProxy->minorVersion() >= VM_PROXY_MINOR;
}

EXPORT(sqInt)
initialiseModule(void)
{
	if (async_protocol() != ASYNC_PROTOCOL)
		return 0;
	owner = async_owner_new("ZstdPlugin");
	return owner != NULL;
}

EXPORT(sqInt)
shutdownModule(void)
{
	if (owner) {
		async_owner_shutdown(owner);
		owner = NULL;
	}
	return 1;
}


/*** Primitives ***/

/* The workers a compressor may ask for: min(4, CPUs) natively, 0 on Emscripten */
static int64_t
maxWorkers(void)
{
#ifdef __EMSCRIPTEN__
	return 0;
#else
	int64_t slots[ASYNC_INFO_SLOTS];

	if (async_info(slots, ASYNC_INFO_SLOTS) != ASYNC_INFO_SLOTS || slots[ASYNC_INFO_CPUS] < 1)
		return 1;
	return slots[ASYNC_INFO_CPUS] < 4 ? slots[ASYNC_INFO_CPUS] : 4;
#endif
}

/* primitiveInfo: the plugin and zstd, as an Array */
EXPORT(sqInt)
primitiveInfo(void)
{
	sqInt array, version;
	char *bytes;
	size_t length = sizeof VERSION - 1;
	int64_t values[INFO_SLOTS];

	if (interpreterProxy->methodArgumentCount() != 0)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	values[0] = PROTOCOL;
	values[1] = 0;			/* the version string */
	values[2] = ZSTD_versionNumber();
	values[3] = ZSTD_minCLevel();
	values[4] = ZSTD_maxCLevel();
	values[5] = ZSTD_defaultCLevel();
	values[6] = maxWorkers();
	values[7] = 0;			/* held bytes */
	values[8] = BUDGET;
	values[9] = 0;			/* open streams */
	values[10] = SYNC_MAX;
	values[11] = STEP_UNIT;
	version = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classString(), (sqInt)length);
	if (!version)
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	bytes = interpreterProxy->firstIndexableField(version);
	for (size_t i = 0; i < length; i++)
		bytes[i] = VERSION[i];
	interpreterProxy->pushRemappableOop(version);
	array = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), INFO_SLOTS);
	version = interpreterProxy->popRemappableOop();
	if (!array)
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	for (int i = 0; i < INFO_SLOTS; i++)
		interpreterProxy->storePointerofObjectwithValue(i, array,
			i == 1 ? version : interpreterProxy->integerObjectOf((sqInt)values[i]));
	return interpreterProxy->methodReturnValue(array);
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "ZstdPlugin";
void* ZstdPlugin_exports[][3] = {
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
