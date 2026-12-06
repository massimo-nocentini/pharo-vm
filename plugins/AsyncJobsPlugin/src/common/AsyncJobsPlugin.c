/* AsyncJobsPlugin.c -- the generic primitives of the asynchronous jobs of
 * the VM core (include/pharovm/asyncJobs.h, src/common/sqAsyncJobs.c): the
 * ones that do not depend on the kind of a job.  A plugin with jobs of its
 * own (ZstdPlugin) has only its submit and collect primitives; the image
 * (AsyncJobsPrimitives, group AsyncJobs of vm-plugins-primitives.st) reaches
 * the pool, the states, the cancels, the discards and the completion ring of
 * every job through these.  Protocol 1, 'AsyncJobsPlugin 1.0'.
 *
 * Natively it is the shared library libAsyncJobsPlugin, which links
 * libPharoVMCore for the async_* functions (a VM without them does not load
 * it: RTLD_NOW); in the Emscripten VM it is a builtin plugin
 * (SQUEAK_BUILTIN_PLUGIN), whose exports table
 * cmake/emscripten/genPrimitiveTable.cmake parses line by line (keep the
 * layout: a tab, then {(void*)_m, "name\000\ddd", (void*)fn},).
 *
 * Primitives (receiver: AsyncJobsPrimitives class; ids, keys and values are
 * SmallIntegers):
 *   primitiveInfo                  an Array: protocol, version string, mode
 *                                  (1 threads, 2 slices, 3 wasm), threads, max
 *                                  threads, CPUs, queued, running, finished
 *                                  not discarded, submitted total, completed
 *                                  total, semaphore index, ring high-water
 *   primitiveConfigure t i         threads now (t -1..64, i -1 or an
 *                                  external semaphore index; -1 leaves a value)
 *   primitiveNextFinished anArray  n: the triples clientKey, state, value of n
 *                                  finished jobs written into slots 1..3n (an
 *                                  Array of 3 .. 3 x 1024 slots, a multiple of 3)
 *   primitiveState id anArray      the state; the value and the progress in
 *                                  slots 1 and 2
 *   primitiveCancel id             true, or false when it had finished
 *   primitiveDiscard id            true
 *   primitiveRunSlice ms           the jobs left runnable, after running steps
 *                                  for ms milliseconds on the VM thread (slice
 *                                  mode and the tests; on Emscripten the VM
 *                                  runs them in vm_resume: 0, nothing run)
 *   primitiveSubmitProbe k a key   the id of a probe job: k 0 noop, 1 spin a
 *                                  microseconds (in steps of at most 1 ms,
 *                                  the cancel checked every 1000 iterations),
 *                                  2 sleep a microseconds (in steps of at most
 *                                  1 ms; unsupported on Emscripten), 3 fail with
 *                                  the code -a (a >= 1)
 * Failures: PrimErrBadNumArgs, PrimErrBadArgument (a kind or range),
 * PrimErrNoModification (a read-only Array), PrimErrNotFound (a stale or
 * unknown id), PrimErrUnsupported (sleep on Emscripten), and at a submit
 * PrimErrLimitExceeded (ASYNC_MAX_JOBS jobs), PrimErrNoCMemory,
 * PrimErrOperationFailed (no thread could be started), PrimErrInappropriate
 * (the plugin is being unloaded).
 *
 * Only primitiveInfo allocates in object memory (13 slots and a 19-byte
 * String); every other result is a SmallInteger, a Boolean, or is written
 * into an Array the image allocated.  The owner of the probe jobs is made in
 * initialiseModule and shut down in shutdownModule: an unload cancels them,
 * waits until none of their steps runs, and their records come back
 * CANCELLED with the value ASYNC_E_CLOSING.
 */

#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
#ifdef _WIN32
# ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
# endif
# include <windows.h>			/* Sleep, as heartbeat.c */
#endif

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */
#include "pharovm/asyncJobs.h"	/* before EXPORT is redefined below */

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

#define VERSION "AsyncJobsPlugin 1.0"
#define INFO_SLOTS 13
#define MAX_TRIPLES 1024
#define PROBE_STEP_NS 1000000		/* 1 ms */

/* the range of a SmallInteger of 64-bit Spur */
#define SMALL_MIN (-((int64_t)1 << 60))
#define SMALL_MAX (((int64_t)1 << 60) - 1)

static struct VirtualMachine *interpreterProxy;
static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"AsyncJobsPlugin (i)";
#else
	"AsyncJobsPlugin (e)";
#endif
static AsyncOwner *owner;

EXPORT(const char*) getModuleName(void);
EXPORT(sqInt) initialiseModule(void);
EXPORT(sqInt) primitiveCancel(void);
EXPORT(sqInt) primitiveConfigure(void);
EXPORT(sqInt) primitiveDiscard(void);
EXPORT(sqInt) primitiveInfo(void);
EXPORT(sqInt) primitiveNextFinished(void);
EXPORT(sqInt) primitiveRunSlice(void);
EXPORT(sqInt) primitiveState(void);
EXPORT(sqInt) primitiveSubmitProbe(void);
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
	owner = async_owner_new("AsyncJobsPlugin");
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


/*** Arguments and results ***/

static int
isIntegerAt(int offset)
{
	return interpreterProxy->isIntegerObject(interpreterProxy->stackValue(offset));
}

static sqInt
integerAt(int offset)
{
	return interpreterProxy->integerValueOf(interpreterProxy->stackValue(offset));
}

/* The SmallInteger of value, or nil outside the range */
static sqInt
integerOrNil(int64_t value)
{
	return value >= SMALL_MIN && value <= SMALL_MAX
		? interpreterProxy->integerObjectOf((sqInt)value)
		: interpreterProxy->nilObject();
}

/* 0, or the error of an argument that is not a writable Array of at least
 * minSlots slots */
static sqInt
checkArray(sqInt array, sqInt minSlots)
{
	if (!interpreterProxy->isArray(array) || interpreterProxy->slotSizeOf(array) < minSlots)
		return PrimErrBadArgument;
	if (interpreterProxy->isOopImmutable(array))
		return PrimErrNoModification;
	return 0;
}

static sqInt
failForSubmit(int64_t answer)
{
	switch (answer) {
	case ASYNC_E_LIMIT: return interpreterProxy->primitiveFailFor(PrimErrLimitExceeded);
	case ASYNC_E_NOMEM: return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	case ASYNC_E_NORUNNER: return interpreterProxy->primitiveFailFor(PrimErrOperationFailed);
	case ASYNC_E_CLOSING: return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	default: return interpreterProxy->primitiveFailFor(PrimErrOperationFailed);
	}
}


/*** The probes ***/

enum { PROBE_NOOP = 0, PROBE_SPIN = 1, PROBE_SLEEP = 2, PROBE_FAIL = 3 };

typedef struct {
	int kind;
	int64_t argument;
	int64_t start;			/* async_now_ns() of the first step */
} Probe;

static int
probeStep(void *data, const AsyncStepContext *ctx)
{
	Probe *probe = data;
	int64_t now = async_now_ns(), until, stepEnd;

	switch (probe->kind) {
	case PROBE_NOOP:
		return ASYNC_STEP_DONE;
	case PROBE_FAIL:
		return (int)-probe->argument;
	case PROBE_SPIN:
	case PROBE_SLEEP:
		if (probe->start == 0)
			probe->start = now;
		until = probe->start + probe->argument * 1000;
		stepEnd = now + PROBE_STEP_NS;
		if (stepEnd > ctx->deadlineNs)
			stepEnd = ctx->deadlineNs;
		if (stepEnd > until)
			stepEnd = until;
		if (probe->kind == PROBE_SPIN) {
			volatile uint64_t sink = 0;

			while (!async_cancelled(ctx) && async_now_ns() < stepEnd)
				for (int i = 0; i < 1000; i++)
					sink += (uint64_t)i;
		} else if (stepEnd > now) {
#ifdef _WIN32
			/* whole milliseconds, rounded up (a step is at most 1 ms) */
			Sleep((DWORD)((stepEnd - now + 999999) / 1000000));
#else
			struct timespec ts = { (time_t)((stepEnd - now) / 1000000000), (long)((stepEnd - now) % 1000000000) };

			while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
				;
#endif
		}
		now = async_now_ns();
		async_set_progress(ctx, (now - probe->start) / 1000);
		return now >= until ? ASYNC_STEP_DONE : ASYNC_STEP_MORE;
	}
	return -1;
}

static void
probeRelease(void *data)
{
	free(data);
}

static const AsyncJobKind probeKind = { "AsyncJobsPlugin.probe", probeStep, probeRelease };


/*** Primitives ***/

/* primitiveInfo: the pool, as an Array (the one primitive that allocates) */
EXPORT(sqInt)
primitiveInfo(void)
{
	int64_t slots[ASYNC_INFO_SLOTS];
	sqInt array, version;
	char *bytes;
	size_t length = sizeof VERSION - 1;
	static const int order[] = {
		ASYNC_INFO_MODE, ASYNC_INFO_THREADS, ASYNC_INFO_MAX_THREADS, ASYNC_INFO_CPUS, ASYNC_INFO_QUEUED,
		ASYNC_INFO_RUNNING, ASYNC_INFO_FINISHED, ASYNC_INFO_SUBMITTED, ASYNC_INFO_COMPLETED,
		ASYNC_INFO_SEMAPHORE, ASYNC_INFO_RING_HIGH_WATER };

	if (interpreterProxy->methodArgumentCount() != 0)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (async_info(slots, ASYNC_INFO_SLOTS) != ASYNC_INFO_SLOTS)
		return interpreterProxy->primitiveFailFor(PrimErrOperationFailed);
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
	interpreterProxy->storePointerofObjectwithValue(0, array, integerOrNil(slots[ASYNC_INFO_PROTOCOL]));
	interpreterProxy->storePointerofObjectwithValue(1, array, version);
	for (int i = 0; i < (int)(sizeof order / sizeof order[0]); i++)
		interpreterProxy->storePointerofObjectwithValue(2 + i, array, integerOrNil(slots[order[i]]));
	return interpreterProxy->methodReturnValue(array);
}

/* primitiveConfigure: threads semaphoreIndex */
EXPORT(sqInt)
primitiveConfigure(void)
{
	sqInt threads, index;
	int answer;

	if (interpreterProxy->methodArgumentCount() != 2)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!isIntegerAt(1) || !isIntegerAt(0))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	threads = integerAt(1);
	index = integerAt(0);
	if (threads < -1 || threads > ASYNC_MAX_THREADS || index < -1)
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	answer = async_configure((int)threads, (int64_t)index);
	if (answer < 0)
		return interpreterProxy->primitiveFailFor(PrimErrOperationFailed);
	return interpreterProxy->methodReturnInteger(answer);
}

/* primitiveNextFinished: anArray */
EXPORT(sqInt)
primitiveNextFinished(void)
{
	sqInt array, slots, error;
	int64_t triples[3 * MAX_TRIPLES];
	int n;

	if (interpreterProxy->methodArgumentCount() != 1)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	array = interpreterProxy->stackValue(0);
	if ((error = checkArray(array, 3)))
		return interpreterProxy->primitiveFailFor(error);
	slots = interpreterProxy->slotSizeOf(array);
	if (slots % 3 != 0 || slots > 3 * MAX_TRIPLES)
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	n = async_next_finished(triples, (int)(slots / 3));
	for (int i = 0; i < 3 * n; i++)
		interpreterProxy->storePointerofObjectwithValue(i, array, integerOrNil(triples[i]));
	return interpreterProxy->methodReturnInteger(n);
}

/* primitiveState: id into: anArray */
EXPORT(sqInt)
primitiveState(void)
{
	sqInt array, error;
	int64_t value = 0, progress = 0;
	int state;

	if (interpreterProxy->methodArgumentCount() != 2)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!isIntegerAt(1))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	array = interpreterProxy->stackValue(0);
	if ((error = checkArray(array, 2)))
		return interpreterProxy->primitiveFailFor(error);
	state = async_state((int64_t)integerAt(1), &value, &progress);
	if (state < 0)
		return interpreterProxy->primitiveFailFor(PrimErrNotFound);
	interpreterProxy->storePointerofObjectwithValue(0, array, integerOrNil(value));
	interpreterProxy->storePointerofObjectwithValue(1, array, integerOrNil(progress));
	return interpreterProxy->methodReturnInteger(state);
}

/* primitiveCancel: id */
EXPORT(sqInt)
primitiveCancel(void)
{
	int answer;

	if (interpreterProxy->methodArgumentCount() != 1)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!isIntegerAt(0))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	answer = async_cancel((int64_t)integerAt(0));
	if (answer < 0)
		return interpreterProxy->primitiveFailFor(PrimErrNotFound);
	return interpreterProxy->methodReturnBool(answer == 1);
}

/* primitiveDiscard: id */
EXPORT(sqInt)
primitiveDiscard(void)
{
	if (interpreterProxy->methodArgumentCount() != 1)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!isIntegerAt(0))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	if (async_discard((int64_t)integerAt(0)) < 0)
		return interpreterProxy->primitiveFailFor(PrimErrNotFound);
	return interpreterProxy->methodReturnBool(1);
}

/* primitiveRunSlice: milliseconds (0 .. 10000) */
EXPORT(sqInt)
primitiveRunSlice(void)
{
	sqInt ms;
	int left;

	if (interpreterProxy->methodArgumentCount() != 1)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!isIntegerAt(0) || (ms = integerAt(0)) < 0 || ms > 10000)
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
#ifdef __EMSCRIPTEN__
	/* the VM runs the steps between its slices (vm_resume) */
	return interpreterProxy->methodReturnInteger(0);
#else
	left = async_run_slice((int64_t)ms * 1000000);
	if (left < 0)
		return interpreterProxy->primitiveFailFor(PrimErrOperationFailed);
	return interpreterProxy->methodReturnInteger(left);
#endif
}

/* primitiveSubmitProbe: kind arg: anInteger key: clientKey */
EXPORT(sqInt)
primitiveSubmitProbe(void)
{
	sqInt kind, argument, key;
	Probe *probe;
	int64_t id;

	if (interpreterProxy->methodArgumentCount() != 3)
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	if (!isIntegerAt(2) || !isIntegerAt(1) || !isIntegerAt(0))
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	kind = integerAt(2);
	argument = integerAt(1);
	key = integerAt(0);
	if (kind < PROBE_NOOP || kind > PROBE_FAIL || argument < 0
	 || (kind == PROBE_FAIL && (argument < 1 || argument > 0x7FFFFFFF))
	 || argument > (sqInt)1 << 40)
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
#ifdef __EMSCRIPTEN__
	if (kind == PROBE_SLEEP)
		return interpreterProxy->primitiveFailFor(PrimErrUnsupported);
#endif
	if (!owner)
		return interpreterProxy->primitiveFailFor(PrimErrInappropriate);
	probe = calloc(1, sizeof *probe);
	if (!probe)
		return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	probe->kind = (int)kind;
	probe->argument = argument;
	id = async_submit(owner, &probeKind, probe, (int64_t)key, 0);
	if (id < 0) {
		free(probe);
		return failForSubmit(id);
	}
	return interpreterProxy->methodReturnInteger((sqInt)id);
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "AsyncJobsPlugin";
void* AsyncJobsPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveCancel\000\000", (void*)primitiveCancel},
	{(void*)_m, "primitiveConfigure\000\000", (void*)primitiveConfigure},
	{(void*)_m, "primitiveDiscard\000\000", (void*)primitiveDiscard},
	{(void*)_m, "primitiveInfo\000\000", (void*)primitiveInfo},
	{(void*)_m, "primitiveNextFinished\000\000", (void*)primitiveNextFinished},
	{(void*)_m, "primitiveRunSlice\000\000", (void*)primitiveRunSlice},
	{(void*)_m, "primitiveState\000\000", (void*)primitiveState},
	{(void*)_m, "primitiveSubmitProbe\000\000", (void*)primitiveSubmitProbe},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* ifdef SQUEAK_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveCancelAccessorDepth = 0;
EXPORT(signed char) primitiveConfigureAccessorDepth = 0;
EXPORT(signed char) primitiveDiscardAccessorDepth = 0;
EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitiveNextFinishedAccessorDepth = 0;
EXPORT(signed char) primitiveRunSliceAccessorDepth = 0;
EXPORT(signed char) primitiveStateAccessorDepth = 0;
EXPORT(signed char) primitiveSubmitProbeAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
