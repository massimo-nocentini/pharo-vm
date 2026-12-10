/* WebJSPlugin.c -- synchronous JavaScript/DOM bridge for main-thread embedding (Emscripten only)
 *
 * A builtin plugin, written by hand in the form Slang generates, so that the
 * build's void primitive trampolines (cmake/emscripten/genPrimitiveTable.cmake)
 * apply to its exports table as they do to the generated plugins'.
 *
 * Security boundary:
 * - Module.webJS (packaging/emscripten/host/web-js.js) is NOT enabled by
 *   default and is loaded lazily by PharoEmbed only when bridge: true.
 *   Web Workers (Console, World, Notebook) and the node CLI leave Module.webJS
 *   unset, so primitiveJSIsAvailable answers false, primitiveJSInvoke fails
 *   with PrimErrUnsupported (primitiveJSCopyReply with PrimErrInappropriate),
 *   and the lifecycle/cleanup primitives (Open/Claim/Drop/Release/
 *   SetListenerPaused, NextEvent) answer false / nil as no-ops.
 * - WebChannel registers active #vm-origin call processes (and their cancel
 *   terminators) in a C-owned, GC-rooted slot table via
 *   primitiveJSTrackVMOrigin: / primitiveJSUntrackVMOrigin: (both refused from
 *   tracked #vm processes).  Every bridge operation primitive checks whether
 *   activeProcess() is in that table and fails with PrimErrNoModification
 *   before reaching JavaScript.  This is a best-effort process guard on the
 *   call process itself (not a confinement sandbox: code that hands a block to
 *   another process via fork/defer runs outside the tracked process).
 *
 * Memory, GC & concurrency safety:
 * - primitiveJSInvoke:meta: passes request bytes straight from HEAPU8 to JS,
 *   which executes synchronously, buffers the binary TLV reply under a unique
 *   reply token on the host, writes (token, size) as SmallIntegers into the
 *   caller-supplied 2-element meta Array, and answers size.  Performs ZERO
 *   Spur allocations so retryPrimitiveOnFailure can never re-execute the JS
 *   side effect on PrimErrNoMemory, and multiple Smalltalk processes (or
 *   re-entrant OOM/error handlers and debuggers) can invoke concurrently
 *   without any image-side lock.
 * - Smalltalk allocates ByteArray new: size normally, copies via
 *   primitiveJSCopyReply:token:, decodes, and claims or drops via
 *   primitiveJSClaimReply: / primitiveJSDropReply:.
 * - primitiveJSNextEvent:controlOnly: writes into a caller-supplied ByteArray
 *   with zero Spur allocation.
 */

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions */

#define true 1
#define false 0
#define null 0

#include <limits.h>
#include <emscripten.h>

#ifndef PrimErrLimitExceeded
# define PrimErrLimitExceeded 15
#endif

#define VM_ORIGIN_MAX 512

#if !defined(SQUEAK_BUILTIN_PLUGIN)
# error "WebJSPlugin is a builtin plugin"
#endif

extern int ioGetMaxExtSemTableSize(void);
extern sqInt isCompiledMethod(sqInt objOop);
extern sqInt activeProcess(void);


/*** Module.webJS (packaging/emscripten/host/web-js.js) ***
 *
 * Pointers arrive in JavaScript as BigInt in wasm64: Number() them.
 * HEAPU8 / HEAP32 are read inside each body because memory growth replaces them.
 * Nothing is ever thrown across the C/Wasm boundary.
 */

EM_JS(int, js_bridge_available, (void), {
	try {
		return (Module['webJS'] && Module['webJS'].isAvailable) ? 1 : 0;
	} catch (e) { err('webJS.isAvailable: ' + e); }
	return 0;
});

EM_JS(int, js_bridge_open, (int semaphoreIndex), {
	try {
		return Module['webJS'] ? Module['webJS'].open(semaphoreIndex) : 0;
	} catch (e) { err('webJS.open: ' + e); }
	return 0;
});

EM_JS(int, js_bridge_invoke, (const char *req, int size, int *outToken, int *outHasHandles), {
	try {
		if (!Module['webJS'] || !Module['webJS'].isAvailable) return -2;
		var start = Number(req);
		var res = Module['webJS'].invokeToken(HEAPU8.subarray(start, start + size));
		if (typeof res === 'number') return res;
		HEAP32[Number(outToken) >> 2] = res.token | 0;
		HEAP32[Number(outHasHandles) >> 2] = res.hasHandles ? 1 : 0;
		return res.size | 0;
	} catch (e) { err('webJS.invokeToken: ' + e); }
	return -1;
});

EM_JS(int, js_bridge_copy_reply, (char *to, int size, int token), {
	try {
		if (!Module['webJS']) return -1;
		var start = Number(to);
		return Module['webJS'].copyReplyToken(HEAPU8.subarray(start, start + size), token, true);
	} catch (e) { err('webJS.copyReplyToken: ' + e); }
	return -1;
});

EM_JS(int, js_bridge_claim_reply, (int token), {
	try {
		return (Module['webJS'] && Module['webJS'].claimReplyToken)
			? (Module['webJS'].claimReplyToken(token) ? 1 : 0)
			: 0;
	} catch (e) { err('webJS.claimReplyToken: ' + e); }
	return 0;
});

EM_JS(int, js_bridge_drop_reply, (int token), {
	try {
		return (Module['webJS'] && Module['webJS'].dropReplyToken)
			? (Module['webJS'].dropReplyToken(token) ? 1 : 0)
			: 0;
	} catch (e) { err('webJS.dropReplyToken: ' + e); }
	return 0;
});

EM_JS(int, js_bridge_release, (int handle, int epoch), {
	try {
		return Module['webJS'] ? Module['webJS'].release(handle, epoch) : 0;
	} catch (e) { err('webJS.release: ' + e); }
	return 0;
});

EM_JS(int, js_bridge_next_event_size, (int controlOnly), {
	try {
		return Module['webJS'] ? Module['webJS'].nextEventSize(!!controlOnly) : -1;
	} catch (e) { err('webJS.nextEventSize: ' + e); }
	return -1;
});

EM_JS(int, js_bridge_next_event, (char *to, int size, int controlOnly), {
	try {
		if (!Module['webJS']) return -1;
		var start = Number(to);
		return Module['webJS'].nextEvent(HEAPU8.subarray(start, start + size), !!controlOnly);
	} catch (e) { err('webJS.nextEvent: ' + e); }
	return -1;
});

EM_JS(int, js_bridge_set_listener_paused, (int listenerId, int paused), {
	try {
		if (!Module['webJS'] || !Module['webJS'].setListenerPaused) return 0;
		return Module['webJS'].setListenerPaused(listenerId, !!paused) ? 1 : 0;
	} catch (e) { err('webJS.setListenerPaused: ' + e); }
	return 0;
});


/*** Function Prototypes ***/
static const char *getModuleName(void);
static int isVMOriginProcess(void);
static void primitiveJSClaimReply(void);
static void primitiveJSCopyReply(void);
static void primitiveJSDropReply(void);
static void primitiveJSInvoke(void);
static void primitiveJSIsAvailable(void);
static void primitiveJSIsVMOrigin(void);
static void primitiveJSNextEvent(void);
static void primitiveJSOpen(void);
static void primitiveJSRelease(void);
static void primitiveJSSetListenerPaused(void);
static void primitiveJSTrackVMOrigin(void);
static void primitiveJSUntrackVMOrigin(void);
static sqInt setInterpreter(struct VirtualMachine *anInterpreter);


/*** Variables ***/
static struct VirtualMachine *interpreterProxy;
static const char *moduleName = "WebJSPlugin (i)";
/* C-owned table of active #vm-origin Process oops.  Only slots [0..vmOriginCount-1]
 * are live and registered via addGCRoot so Spur GC updates them across scavenges
 * and compactions without exposing any mutable Smalltalk Array to image code. */
static sqInt vmOriginSlots[VM_ORIGIN_MAX];
static int vmOriginCount = 0;


static const char *
getModuleName(void)
{
	return moduleName;
}


/*	Answer 1 iff the active Smalltalk process is in the C-owned vmOriginSlots
	table (fast path: 1 load when no #vm calls are active). */

static int
isVMOriginProcess(void)
{
	sqInt active;
	int i;

	if (vmOriginCount <= 0) return 0;
	active = activeProcess();
	for (i = 0; i < vmOriginCount; i++) {
		if (vmOriginSlots[i] == active)
			return 1;
	}
	return 0;
}


/*	primitiveJSIsAvailable

	Answer true when the JavaScript/DOM bridge is attached and active
	(main-thread embedding with bridge enabled), else false. */

static void
primitiveJSIsAvailable(void)
{
	interpreterProxy->popthenPush(1, js_bridge_available()
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}


/*	primitiveJSIsVMOrigin

	Answer true iff the active Smalltalk process is currently tracked as a
	#vm-origin process in the C-owned slot table. */

static void
primitiveJSIsVMOrigin(void)
{
	interpreterProxy->popthenPush(1, isVMOriginProcess()
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}


/*	primitiveJSTrackVMOrigin: aProcess

	Add aProcess to the C-owned GC-rooted #vm-origin table.  Refused when
	called from a tracked #vm-origin process. */

static void
primitiveJSTrackVMOrigin(void)
{
	sqInt proc;
	int i;

	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 1) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	proc = interpreterProxy->stackValue(0);
	if (!proc || proc == interpreterProxy->nilObject() || interpreterProxy->isImmediate(proc)) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	for (i = 0; i < vmOriginCount; i++) {
		if (vmOriginSlots[i] == proc) {
			interpreterProxy->popthenPush(2, interpreterProxy->trueObject());
			return;
		}
	}
	if (vmOriginCount >= VM_ORIGIN_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrLimitExceeded);
		return;
	}
	vmOriginSlots[vmOriginCount] = proc;
	if (!interpreterProxy->addGCRoot(&vmOriginSlots[vmOriginCount])) {
		vmOriginSlots[vmOriginCount] = 0;
		interpreterProxy->primitiveFailFor(PrimErrLimitExceeded);
		return;
	}
	vmOriginCount++;
	interpreterProxy->popthenPush(2, interpreterProxy->trueObject());
}


/*	primitiveJSUntrackVMOrigin: aProcess

	Remove aProcess from the C-owned GC-rooted #vm-origin table.  Refused when
	called from a tracked #vm-origin process.  Answers true if removed, else false. */

static void
primitiveJSUntrackVMOrigin(void)
{
	sqInt proc;
	int i, last;

	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 1) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	proc = interpreterProxy->stackValue(0);
	if (!proc || proc == interpreterProxy->nilObject() || interpreterProxy->isImmediate(proc)) {
		interpreterProxy->popthenPush(2, interpreterProxy->falseObject());
		return;
	}
	for (i = 0; i < vmOriginCount; i++) {
		if (vmOriginSlots[i] == proc) {
			last = vmOriginCount - 1;
			if (i != last) {
				vmOriginSlots[i] = vmOriginSlots[last];
			}
			vmOriginSlots[last] = interpreterProxy->nilObject();
			interpreterProxy->removeGCRoot(&vmOriginSlots[last]);
			vmOriginSlots[last] = 0;
			vmOriginCount = last;
			interpreterProxy->popthenPush(2, interpreterProxy->trueObject());
			return;
		}
	}
	interpreterProxy->popthenPush(2, interpreterProxy->falseObject());
}


/*	primitiveJSOpen: semaphoreIndex

	Register the external semaphore signalled when DOM events are queued for
	the image; answer the bridge epoch (positive SmallInteger) or false when
	the bridge is unavailable.  0 closes event delivery and answers whether
	the bridge exists. */

static void
primitiveJSOpen(void)
{
	sqInt semaphoreIndex;
	int answer;

	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 1) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	semaphoreIndex = interpreterProxy->stackIntegerValue(0);
	if (interpreterProxy->failed()
	 || semaphoreIndex < 0 || semaphoreIndex > ioGetMaxExtSemTableSize()) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	answer = js_bridge_open((int)semaphoreIndex);
	if (semaphoreIndex == 0 || answer <= 0) {
		interpreterProxy->popthenPush(2, answer > 0
			? interpreterProxy->trueObject() : interpreterProxy->falseObject());
		return;
	}
	interpreterProxy->popthenPush(2, interpreterProxy->integerObjectOf(answer));
}


/*	primitiveJSInvoke: requestByteArray meta: outMetaArray

	Phase 1 of a synchronous JS bridge call: execute requestByteArray and
	buffer the binary TLV reply on the host keyed by a unique reply token,
	writing (token, hasHandles) into the caller-supplied mutable 2-element
	Array and answering replySize as a SmallInteger.  Performs zero Spur
	allocations so the VM can never retry the JS side effect on
	PrimErrNoMemory.  Fails with PrimErrUnsupported when the bridge is
	unavailable, PrimErrNoModification from a #vm-origin process, or
	PrimErrBadArgument on bad input. */

static void
primitiveJSInvoke(void)
{
	sqInt req, meta;
	sqInt reqSize;
	int replySize, token = 0, hasHandles = 0;

	if (!js_bridge_available()) {
		interpreterProxy->primitiveFailFor(PrimErrUnsupported);
		return;
	}
	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 2) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	req = interpreterProxy->stackValue(1);
	meta = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isKindOfClass(req, interpreterProxy->classByteArray())
	 || isCompiledMethod(req)) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	if (!interpreterProxy->isArray(meta)
	 || interpreterProxy->isOopImmutable(meta)
	 || interpreterProxy->slotSizeOf(meta) < 2) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	reqSize = interpreterProxy->byteSizeOf(req);
	if (reqSize <= 0 || reqSize > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	replySize = js_bridge_invoke(interpreterProxy->firstIndexableField(req), (int)reqSize, &token, &hasHandles);
	if (replySize == -2) {
		interpreterProxy->primitiveFailFor(PrimErrUnsupported);
		return;
	}
	if (replySize == -3) {
		if (token > 0) js_bridge_drop_reply(token);
		interpreterProxy->primitiveFailFor(PrimErrLimitExceeded);
		return;
	}
	if (replySize < 0 || token <= 0) {
		if (token > 0) js_bridge_drop_reply(token);
		interpreterProxy->primitiveFailFor(PrimErrInappropriate);
		return;
	}
	interpreterProxy->storePointerofObjectwithValue(0, meta, interpreterProxy->integerObjectOf(token));
	interpreterProxy->storePointerofObjectwithValue(1, meta, hasHandles
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
	interpreterProxy->popthenPush(3, interpreterProxy->integerObjectOf(replySize));
}


/*	primitiveJSCopyReply: destByteArray token: tokenInteger

	Phase 2 of a synchronous JS bridge call: copy the buffered reply keyed by
	tokenInteger into the caller-allocated mutable ByteArray, keeping any
	minted reply handles pending until primitiveJSClaimReply: or
	primitiveJSDropReply:. */

static void
primitiveJSCopyReply(void)
{
	sqInt dest, token;
	sqInt destSize;
	int copied;

	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 2) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	dest = interpreterProxy->stackValue(1);
	token = interpreterProxy->stackIntegerValue(0);
	if (interpreterProxy->failed() || token <= 0 || token > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	if (!interpreterProxy->isKindOfClass(dest, interpreterProxy->classByteArray())
	 || isCompiledMethod(dest)) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	if (interpreterProxy->isOopImmutable(dest)) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	destSize = interpreterProxy->byteSizeOf(dest);
	if (destSize < 0 || destSize > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	copied = js_bridge_copy_reply(interpreterProxy->firstIndexableField(dest), (int)destSize, (int)token);
	if (copied == -3) {
		interpreterProxy->primitiveFailFor(PrimErrNotFound);
		return;
	}
	if (copied < 0) {
		interpreterProxy->primitiveFailFor(PrimErrInappropriate);
		return;
	}
	interpreterProxy->popthenPush(3, interpreterProxy->integerObjectOf(copied));
}


/*	primitiveJSClaimReply: tokenInteger

	Transfer ownership of any handles minted for tokenInteger to the
	Smalltalk JSObjects just decoded from it.  Answers true if tokenInteger
	was pending and claimed, else false. */

static void
primitiveJSClaimReply(void)
{
	sqInt token;

	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 1) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	token = interpreterProxy->stackIntegerValue(0);
	if (interpreterProxy->failed() || token <= 0 || token > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	interpreterProxy->popthenPush(2, js_bridge_claim_reply((int)token)
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}


/*	primitiveJSDropReply: tokenInteger

	Discard any buffered reply for tokenInteger and release any unclaimed
	handles minted for it.  Answers true iff tokenInteger was still pending
	and dropped by the host (false if already claimed or epoch closed). */

static void
primitiveJSDropReply(void)
{
	sqInt token;

	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 1) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	token = interpreterProxy->stackIntegerValue(0);
	if (interpreterProxy->failed() || token <= 0 || token > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	interpreterProxy->popthenPush(2, js_bridge_drop_reply((int)token)
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}


/*	primitiveJSRelease: handle epoch: epoch

	Release a JS handle from the host table if it belongs to epoch.  Answers
	true if released, false otherwise (unavailable, already released, or stale
	epoch).  Safe to call from Smalltalk finalization without failing;
	refused from #vm-origin processes. */

static void
primitiveJSRelease(void)
{
	sqInt handle, epoch;

	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 2) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	handle = interpreterProxy->stackIntegerValue(1);
	epoch = interpreterProxy->stackIntegerValue(0);
	if (interpreterProxy->failed()
	 || handle < 0 || handle > INT_MAX || epoch < 0 || epoch > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	interpreterProxy->popthenPush(3, js_bridge_release((int)handle, (int)epoch)
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}


/*	primitiveJSNextEvent: destByteArray controlOnly: controlOnlyBoolean

	Pop the next deliverable event or control record into the caller-supplied
	mutable ByteArray, answering the byte count written or nil when none is
	available.  When controlOnlyBoolean is true, only control records
	(listener-gone and GC pressure) are popped so normal DOM events stay
	backpressured in the host queue.  Performs zero Spur allocations. */

static void
primitiveJSNextEvent(void)
{
	sqInt dest;
	sqInt destSize;
	int size, controlOnly, copied;

	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 2) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	dest = interpreterProxy->stackValue(1);
	controlOnly = interpreterProxy->stackValue(0) == interpreterProxy->trueObject();
	if (!interpreterProxy->isKindOfClass(dest, interpreterProxy->classByteArray())
	 || isCompiledMethod(dest)) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	if (interpreterProxy->isOopImmutable(dest)) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	destSize = interpreterProxy->byteSizeOf(dest);
	if (destSize < 0 || destSize > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	size = js_bridge_next_event_size(controlOnly);
	if (size < 0) {
		interpreterProxy->popthenPush(3, interpreterProxy->nilObject());
		return;
	}
	if (destSize < size) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	copied = js_bridge_next_event(interpreterProxy->firstIndexableField(dest), size, controlOnly);
	if (copied != size) {
		interpreterProxy->primitiveFailFor(PrimErrInappropriate);
		return;
	}
	interpreterProxy->popthenPush(3, interpreterProxy->integerObjectOf(copied));
}


/*	primitiveJSSetListenerPaused: listenerId paused: aBoolean

	Pause or resume host-side event delivery for listenerId so one blocked
	listener can be backpressured without starving other listeners. */

static void
primitiveJSSetListenerPaused(void)
{
	sqInt listenerId;
	int paused;

	if (isVMOriginProcess()) {
		interpreterProxy->primitiveFailFor(PrimErrNoModification);
		return;
	}
	if (interpreterProxy->methodArgumentCount() != 2) {
		interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	listenerId = interpreterProxy->stackIntegerValue(1);
	paused = interpreterProxy->stackValue(0) == interpreterProxy->trueObject();
	if (interpreterProxy->failed() || listenerId <= 0 || listenerId > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	interpreterProxy->popthenPush(3, js_bridge_set_listener_paused((int)listenerId, paused)
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}


static sqInt
setInterpreter(struct VirtualMachine *anInterpreter)
{
	int i;

	interpreterProxy = anInterpreter;
	for (i = 0; i < VM_ORIGIN_MAX; i++) vmOriginSlots[i] = 0;
	vmOriginCount = 0;
	return ((interpreterProxy->majorVersion()) == (VM_PROXY_MAJOR))
	 && ((interpreterProxy->minorVersion()) >= (VM_PROXY_MINOR));
}


static char _m[] = "WebJSPlugin";
void* WebJSPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "primitiveJSClaimReply\000\377", (void*)primitiveJSClaimReply},
	{(void*)_m, "primitiveJSCopyReply\000\000", (void*)primitiveJSCopyReply},
	{(void*)_m, "primitiveJSDropReply\000\377", (void*)primitiveJSDropReply},
	{(void*)_m, "primitiveJSInvoke\000\000", (void*)primitiveJSInvoke},
	{(void*)_m, "primitiveJSIsAvailable\000\377", (void*)primitiveJSIsAvailable},
	{(void*)_m, "primitiveJSIsVMOrigin\000\377", (void*)primitiveJSIsVMOrigin},
	{(void*)_m, "primitiveJSNextEvent\000\000", (void*)primitiveJSNextEvent},
	{(void*)_m, "primitiveJSOpen\000\377", (void*)primitiveJSOpen},
	{(void*)_m, "primitiveJSRelease\000\377", (void*)primitiveJSRelease},
	{(void*)_m, "primitiveJSSetListenerPaused\000\377", (void*)primitiveJSSetListenerPaused},
	{(void*)_m, "primitiveJSTrackVMOrigin\000\000", (void*)primitiveJSTrackVMOrigin},
	{(void*)_m, "primitiveJSUntrackVMOrigin\000\000", (void*)primitiveJSUntrackVMOrigin},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{NULL, NULL, NULL}
};
