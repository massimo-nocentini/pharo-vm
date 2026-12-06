/* ZstdPlugin.c -- zstd 1.6.0 compression for the image (cmake/zstd.cmake),
 * the first user of the asynchronous jobs of the VM core
 * (include/pharovm/asyncJobs.h).  Protocol 1, 'ZstdPlugin 1.0'.  The glue:
 * it reads the arguments of a primitive, calls the engine
 * (include/common/zsEngine.h, src/engine/zsEngine.c), and answers or fails.
 *
 * Natively it is the shared library libZstdPlugin, which links
 * libPharoVMCore for the async_* functions (a VM without them does not load
 * it: RTLD_NOW) and zstd statically and hidden (it exports no ZSTD_ symbol);
 * in the Emscripten VM it is a builtin plugin (SQUEAK_BUILTIN_PLUGIN), whose
 * exports table cmake/emscripten/genPrimitiveTable.cmake parses line by line
 * (keep the layout: a tab, then {(void*)_m, "name\000\ddd", (void*)fn},).
 *
 * Primitives (receiver: ZstdPrimitives class; from and to are 1-based and
 * inclusive, to = from - 1 for nothing; sources are a ByteArray or a
 * ByteString, destinations a mutable ByteArray, exactly those classes):
 *   primitiveInfo                       an Array: protocol, version string,
 *                                       ZSTD_versionNumber() (10600), min
 *                                       level, max level, default level, max
 *                                       workers (0 on Emscripten), held bytes,
 *                                       the budget, open streams, the largest
 *                                       synchronous input, the step unit
 *   primitiveCompressBound n            the largest compressed size of n bytes
 *   primitiveCompress src from to level dst
 *                                       one frame (with its content size and
 *                                       a checksum) of at most 256 KiB of
 *                                       input, written at dst's start: its
 *                                       size, or a negative code
 *   primitiveDecompress src from to dst every frame of at most 256 KiB of
 *                                       input, written at dst's start (dst's
 *                                       size is the cap): the size, or a
 *                                       negative code (-2001 when dst is too
 *                                       small)
 *   primitiveContentSize src from to    the decompressed size the frames
 *                                       declare, -1 when one does not, or a
 *                                       negative code
 *   primitiveCompressorNew level workers checksum pledgedSize
 *                                       a stream's handle (workers 0 .. max
 *                                       workers; pledgedSize -1 for unknown)
 *   primitiveDecompressorNew maxOutput windowLogMax
 *                                       a stream's handle (the output cap is
 *                                       mandatory; windowLogMax 0 for 27, or
 *                                       10 .. 27)
 *   primitiveStreamSubmit h src from to end key
 *                                       copies from .. to (at most 1 MiB) and
 *                                       submits the job that works on it, in
 *                                       the stream's lane: the job's id (an
 *                                       AsyncJob of the image, whose record
 *                                       carries key)
 *   primitiveStreamOutputSize h         the bytes made and not taken
 *   primitiveStreamTake h dst index [max]
 *                                       copies (and frees) as many of them as
 *                                       fit into dst from index on (at most
 *                                       max with a fourth argument): the count
 *   primitiveStreamFree h               true: cancels the stream's jobs and
 *                                       frees it (its context in a last job)
 *   primitiveErrorName code             a String naming a negative code (of
 *                                       zstd, of the plugin or of the jobs)
 * Failures: PrimErrBadNumArgs, PrimErrBadArgument (a class, a range, a
 * level, a size), PrimErrNoModification (a read-only destination),
 * PrimErrNotFound (a stale or unknown handle), PrimErrLimitExceeded (too many
 * streams or jobs), PrimErrNoCMemory (no C memory, or the held memory's
 * budget: not the jobs' limit, which the image reports as AsyncJobsLimit),
 * PrimErrInappropriate (a stream that took its last input already, or whose
 * earlier job failed or was cancelled; the plugin being unloaded),
 * PrimErrOperationFailed (no thread could run a job), PrimErrNoMemory
 * (primitiveInfo, primitiveErrorName).
 *
 * The errors of zstd and of the data (a corrupt frame, a cap exceeded) are
 * not failures: the synchronous primitives answer them as negative codes,
 * and a job FAILED carries one as its value; primitiveErrorName names them.
 * Only primitiveInfo and primitiveErrorName allocate in object memory.
 * The owner of the plugin's jobs is made in initialiseModule (which fails on
 * a VM whose asynchronous jobs have another protocol); shutdownModule shuts
 * it down (its jobs come back CANCELLED), then frees every stream and zstd's
 * thread pool, joining zstd's threads, whose code is in this plugin.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */
#include "pharovm/asyncJobs.h"	/* before EXPORT is redefined below */
#include "zsEngine.h"

#include "zstd.h"

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

#ifndef PrimErrLimitExceeded
# define PrimErrLimitExceeded 15
#endif
#ifndef PrimErrOperationFailed
# define PrimErrOperationFailed 24
#endif

#define INFO_SLOTS 12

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
EXPORT(sqInt) primitiveCompress(void);
EXPORT(sqInt) primitiveCompressBound(void);
EXPORT(sqInt) primitiveCompressorNew(void);
EXPORT(sqInt) primitiveContentSize(void);
EXPORT(sqInt) primitiveDecompress(void);
EXPORT(sqInt) primitiveDecompressorNew(void);
EXPORT(sqInt) primitiveErrorName(void);
EXPORT(sqInt) primitiveInfo(void);
EXPORT(sqInt) primitiveStreamFree(void);
EXPORT(sqInt) primitiveStreamOutputSize(void);
EXPORT(sqInt) primitiveStreamSubmit(void);
EXPORT(sqInt) primitiveStreamTake(void);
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
	if (!owner)
		return 0;
	return zs_init(owner);
}

EXPORT(sqInt)
shutdownModule(void)
{
	if (owner) {
		/* cancels the jobs and waits until none of their steps runs; the
		   releases of the close jobs free their streams */
		async_owner_shutdown(owner);
		owner = NULL;
	}
	zs_shutdown();
	return 1;
}


/*** Arguments and results ***/

typedef struct {
	unsigned char *base;
	sqInt size;		/* bytes */
} Bytes;

static sqInt
arg(int index, int count)
{
	return interpreterProxy->stackValue(count - 1 - index);
}

static int
smallAt(int index, int count, sqInt *value)
{
	sqInt oop = arg(index, count);

	if (!interpreterProxy->isIntegerObject(oop))
		return 0;
	*value = interpreterProxy->integerValueOf(oop);
	return 1;
}

static int
booleanAt(int index, int count, int *value)
{
	sqInt oop = arg(index, count);

	if (oop == interpreterProxy->trueObject())
		*value = 1;
	else if (oop == interpreterProxy->falseObject())
		*value = 0;
	else
		return 0;
	return 1;
}

/* A source: a ByteArray or a ByteString, exactly */
static int
sourceOf(sqInt oop, Bytes *bytes)
{
	sqInt cls;

	if (interpreterProxy->isIntegerObject(oop) || !interpreterProxy->isBytes(oop))
		return 0;
	cls = interpreterProxy->fetchClassOf(oop);
	if (cls != interpreterProxy->classByteArray() && cls != interpreterProxy->classString())
		return 0;
	bytes->size = interpreterProxy->byteSizeOf(oop);
	bytes->base = interpreterProxy->firstIndexableField(oop);
	return bytes->size == 0 || bytes->base != NULL;
}

/* A destination: a ByteArray, exactly; 0 or the failure */
static sqInt
destinationOf(sqInt oop, Bytes *bytes)
{
	if (interpreterProxy->isIntegerObject(oop) || !interpreterProxy->isBytes(oop)
	 || interpreterProxy->fetchClassOf(oop) != interpreterProxy->classByteArray())
		return PrimErrBadArgument;
	if (interpreterProxy->isOopImmutable(oop))
		return PrimErrNoModification;
	bytes->size = interpreterProxy->byteSizeOf(oop);
	bytes->base = interpreterProxy->firstIndexableField(oop);
	if (bytes->size != 0 && bytes->base == NULL)
		return PrimErrBadArgument;
	return 0;
}

/* The source at index, and its range from .. to (the two arguments after
 * it), at most max bytes (-1: no limit) */
static int
rangeAt(int index, int count, int64_t max, Bytes *bytes)
{
	sqInt from, to;

	if (!sourceOf(arg(index, count), bytes) || !smallAt(index + 1, count, &from) || !smallAt(index + 2, count, &to))
		return 0;
	if (from < 1 || to < from - 1 || to > bytes->size || (max >= 0 && to - from + 1 > max))
		return 0;
	bytes->base += from - 1;
	bytes->size = to - from + 1;
	return 1;
}

/* The failure of an engine's or a submit's error */
static sqInt
failFor(int64_t code)
{
	switch (code) {
	case ZS_E_NOT_FOUND: return interpreterProxy->primitiveFailFor(PrimErrNotFound);
	case ZS_E_ARGUMENT: return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	case ZS_E_LIMIT:
	case ASYNC_E_LIMIT: return interpreterProxy->primitiveFailFor(PrimErrLimitExceeded);
	case ZS_E_BUDGET:
	case ZS_E_NOMEM:
	case ASYNC_E_NOMEM: return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	case ZS_E_BROKEN:
	case ZS_E_ENDED:
	case ZS_E_CLOSED:
	case ASYNC_E_CLOSING: return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	default: return interpreterProxy->primitiveFailFor(PrimErrOperationFailed);
	}
}

/* A String of the C string (the primitives that allocate) */
static sqInt
stringOf(const char *text)
{
	size_t length = strlen(text);
	sqInt string = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classString(), (sqInt)length);

	if (string)
		memcpy(interpreterProxy->firstIndexableField(string), text, length);
	return string;
}


/*** Primitives ***/

/* primitiveInfo: the plugin and zstd, as an Array */
EXPORT(sqInt)
primitiveInfo(void)
{
	sqInt array, version;
	int64_t values[INFO_SLOTS], info[ZS_INFO_SLOTS];

	if (interpreterProxy->methodArgumentCount() != 0)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	zs_info(info);
	values[0] = ZS_PROTOCOL;
	values[1] = 0;			/* the version string */
	values[2] = ZSTD_versionNumber();
	values[3] = ZSTD_minCLevel();
	values[4] = ZSTD_maxCLevel();
	values[5] = ZSTD_defaultCLevel();
	values[6] = info[ZS_INFO_MAX_WORKERS];
	values[7] = info[ZS_INFO_HELD];
	values[8] = info[ZS_INFO_BUDGET];
	values[9] = info[ZS_INFO_STREAMS];
	values[10] = ZS_SYNC_MAX;
	values[11] = ZS_STEP_UNIT;
	/* instantiateClassindexableSize never runs a GC (Spur schedules a
	   scavenge and allocates in old space when eden is full): version
	   stays where it is while the Array is made */
	if (!(version = stringOf(ZS_VERSION)))
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	array = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), INFO_SLOTS);
	if (!array)
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	for (int i = 0; i < INFO_SLOTS; i++)
		interpreterProxy->storePointerofObjectwithValue(i, array,
			i == 1 ? version : interpreterProxy->integerObjectOf((sqInt)values[i]));
	return interpreterProxy->methodReturnValue(array);
}

/* primitiveCompressBound: n */
EXPORT(sqInt)
primitiveCompressBound(void)
{
	sqInt n;
	int64_t bound;

	if (interpreterProxy->methodArgumentCount() != 1)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!smallAt(0, 1, &n) || (bound = zs_compress_bound((int64_t)n)) < 0)
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	return interpreterProxy->methodReturnInteger((sqInt)bound);
}

/* primitiveCompress: src from: a to: b level: l into: dst */
EXPORT(sqInt)
primitiveCompress(void)
{
	Bytes src, dst;
	sqInt level, error;
	int64_t answer;

	if (interpreterProxy->methodArgumentCount() != 5)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!rangeAt(0, 5, ZS_SYNC_MAX, &src) || !smallAt(3, 5, &level)
	 || level < ZSTD_minCLevel() || level > ZSTD_maxCLevel())
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	if ((error = destinationOf(arg(4, 5), &dst)))
		return interpreterProxy->primitiveFailFor(error);
	answer = zs_compress(src.base, (size_t)src.size, (int)level, dst.base, (size_t)dst.size);
	if (answer == ZS_E_NOMEM || answer == ZS_E_ARGUMENT)
		return failFor(answer);
	return interpreterProxy->methodReturnInteger((sqInt)answer);
}

/* primitiveDecompress: src from: a to: b into: dst */
EXPORT(sqInt)
primitiveDecompress(void)
{
	Bytes src, dst;
	sqInt error;
	int64_t answer;

	if (interpreterProxy->methodArgumentCount() != 4)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!rangeAt(0, 4, ZS_SYNC_MAX, &src))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	if ((error = destinationOf(arg(3, 4), &dst)))
		return interpreterProxy->primitiveFailFor(error);
	answer = zs_decompress(src.base, (size_t)src.size, dst.base, (size_t)dst.size);
	if (answer == ZS_E_NOMEM)
		return failFor(answer);
	return interpreterProxy->methodReturnInteger((sqInt)answer);
}

/* primitiveContentSize: src from: a to: b */
EXPORT(sqInt)
primitiveContentSize(void)
{
	Bytes src;

	if (interpreterProxy->methodArgumentCount() != 3)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!rangeAt(0, 3, -1, &src))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	return interpreterProxy->methodReturnInteger((sqInt)zs_content_size(src.base, (size_t)src.size));
}

/* primitiveCompressorNew: level workers: n checksum: aBoolean pledgedSize: s */
EXPORT(sqInt)
primitiveCompressorNew(void)
{
	sqInt level, workers, pledged;
	int checksum;
	int64_t handle;

	if (interpreterProxy->methodArgumentCount() != 4)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!smallAt(0, 4, &level) || !smallAt(1, 4, &workers) || !booleanAt(2, 4, &checksum) || !smallAt(3, 4, &pledged)
	 || level < ZSTD_minCLevel() || level > ZSTD_maxCLevel() || workers < 0 || workers > 64 || pledged < -1)
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	handle = zs_compressor_new((int)level, (int)workers, checksum, (int64_t)pledged);
	if (handle < 0)
		return failFor(handle);
	return interpreterProxy->methodReturnInteger((sqInt)handle);
}

/* primitiveDecompressorNew: maxOutput windowLogMax: w */
EXPORT(sqInt)
primitiveDecompressorNew(void)
{
	sqInt maxOutput, windowLog;
	int64_t handle;

	if (interpreterProxy->methodArgumentCount() != 2)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!smallAt(0, 2, &maxOutput) || !smallAt(1, 2, &windowLog) || maxOutput < 0
	 || windowLog < 0 || windowLog > ZS_WINDOW_LOG_DEFAULT || (windowLog != 0 && windowLog < ZS_WINDOW_LOG_MIN))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	handle = zs_decompressor_new((int64_t)maxOutput, (int)windowLog);
	if (handle < 0)
		return failFor(handle);
	return interpreterProxy->methodReturnInteger((sqInt)handle);
}

/* primitiveStreamSubmit: h input: src from: a to: b end: aBoolean key: k */
EXPORT(sqInt)
primitiveStreamSubmit(void)
{
	Bytes src;
	sqInt handle, key;
	int end;
	int64_t id;

	if (interpreterProxy->methodArgumentCount() != 6)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!smallAt(0, 6, &handle) || !rangeAt(1, 6, ZS_SUBMIT_MAX, &src) || !booleanAt(4, 6, &end) || !smallAt(5, 6, &key))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	id = zs_stream_submit((int64_t)handle, src.base, (size_t)src.size, end, (int64_t)key);
	if (id < 0)
		return failFor(id);
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

/* primitiveStreamOutputSize: h */
EXPORT(sqInt)
primitiveStreamOutputSize(void)
{
	sqInt handle;
	int64_t size;

	if (interpreterProxy->methodArgumentCount() != 1)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!smallAt(0, 1, &handle))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	if ((size = zs_stream_output_size((int64_t)handle)) < 0)
		return failFor(size);
	return interpreterProxy->methodReturnInteger((sqInt)size);
}

/* primitiveStreamTake: h into: dst at: index [count: max]: at most max bytes
 * (all that fit when there is no fourth argument), so that the image can take
 * a large output straight into its answer a bounded piece at a time */
EXPORT(sqInt)
primitiveStreamTake(void)
{
	Bytes dst;
	sqInt handle, index, error, max, room;
	int64_t count;
	int argc = (int)interpreterProxy->methodArgumentCount();

	if (argc != 3 && argc != 4)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!smallAt(0, argc, &handle) || !smallAt(2, argc, &index))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	if ((error = destinationOf(arg(1, argc), &dst)))
		return interpreterProxy->primitiveFailFor(error);
	if (index < 1 || index > dst.size + 1)
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	room = dst.size - index + 1;
	if (argc == 4) {
		if (!smallAt(3, argc, &max) || max < 0)
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		if (max < room)
			room = max;
	}
	count = zs_stream_take((int64_t)handle, dst.base + index - 1, (size_t)room);
	if (count < 0)
		return failFor(count);
	return interpreterProxy->methodReturnInteger((sqInt)count);
}

/* primitiveStreamFree: h */
EXPORT(sqInt)
primitiveStreamFree(void)
{
	sqInt handle;
	int answer;

	if (interpreterProxy->methodArgumentCount() != 1)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!smallAt(0, 1, &handle))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	if ((answer = zs_stream_free((int64_t)handle)) < 0)
		return failFor(answer);
	return interpreterProxy->methodReturnBool(1);
}

/* primitiveErrorName: code */
EXPORT(sqInt)
primitiveErrorName(void)
{
	sqInt code, name;

	if (interpreterProxy->methodArgumentCount() != 1)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!smallAt(0, 1, &code))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	if (!(name = stringOf(zs_error_name((int64_t)code))))
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	return interpreterProxy->methodReturnValue(name);
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "ZstdPlugin";
void* ZstdPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveCompress\000\000", (void*)primitiveCompress},
	{(void*)_m, "primitiveCompressBound\000\000", (void*)primitiveCompressBound},
	{(void*)_m, "primitiveCompressorNew\000\000", (void*)primitiveCompressorNew},
	{(void*)_m, "primitiveContentSize\000\000", (void*)primitiveContentSize},
	{(void*)_m, "primitiveDecompress\000\000", (void*)primitiveDecompress},
	{(void*)_m, "primitiveDecompressorNew\000\000", (void*)primitiveDecompressorNew},
	{(void*)_m, "primitiveErrorName\000\000", (void*)primitiveErrorName},
	{(void*)_m, "primitiveInfo\000\000", (void*)primitiveInfo},
	{(void*)_m, "primitiveStreamFree\000\000", (void*)primitiveStreamFree},
	{(void*)_m, "primitiveStreamOutputSize\000\000", (void*)primitiveStreamOutputSize},
	{(void*)_m, "primitiveStreamSubmit\000\000", (void*)primitiveStreamSubmit},
	{(void*)_m, "primitiveStreamTake\000\000", (void*)primitiveStreamTake},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* ifdef SQUEAK_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveCompressAccessorDepth = 0;
EXPORT(signed char) primitiveCompressBoundAccessorDepth = 0;
EXPORT(signed char) primitiveCompressorNewAccessorDepth = 0;
EXPORT(signed char) primitiveContentSizeAccessorDepth = 0;
EXPORT(signed char) primitiveDecompressAccessorDepth = 0;
EXPORT(signed char) primitiveDecompressorNewAccessorDepth = 0;
EXPORT(signed char) primitiveErrorNameAccessorDepth = 0;
EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitiveStreamFreeAccessorDepth = 0;
EXPORT(signed char) primitiveStreamOutputSizeAccessorDepth = 0;
EXPORT(signed char) primitiveStreamSubmitAccessorDepth = 0;
EXPORT(signed char) primitiveStreamTakeAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
