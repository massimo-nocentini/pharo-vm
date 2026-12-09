/* WebJSPlugin.c -- synchronous JavaScript/DOM bridge for main-thread embedding (Emscripten only)
 *
 * A builtin plugin, written by hand in the form Slang generates, so that the
 * build's void primitive trampolines (cmake/emscripten/genPrimitiveTable.cmake)
 * apply to its exports table as they do to the generated plugins'.
 *
 * Security boundary: Module.webJS (packaging/emscripten/host/web-js.js) is NOT
 * enabled by default.  Web Workers (Console, World, Notebook) and the node CLI
 * leave Module.webJS unset, so primitiveJSIsAvailable answers false and every
 * operation primitive fails with PrimErrUnsupported.  Only main-thread
 * embedding (PharoEmbed, opt-in) or an explicit host attaches Module.webJS.
 *
 * Memory & GC safety: primitiveJSInvoke passes request bytes straight from
 * HEAPU8 to JS, which executes synchronously, buffers the binary TLV reply on
 * the JS side, and returns its byte length as a SmallInteger.  No Spur
 * allocation occurs in primitiveJSInvoke, so the VM's retryPrimitiveOnFailure
 * can never re-execute the JavaScript side effect on PrimErrNoMemory.
 * Smalltalk allocates the reply ByteArray normally (with standard GC), copies
 * the bytes via primitiveJSCopyReply, decodes uninterruptibly, and claims or
 * drops any minted handles via primitiveJSClaimReply / primitiveJSDropReply.
 * Likewise, primitiveJSNextEvent writes into a caller-supplied ByteArray with
 * zero Spur allocation.
 */

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions */

#define true 1
#define false 0
#define null 0

#include <limits.h>
#include <emscripten.h>

#if !defined(SQUEAK_BUILTIN_PLUGIN)
# error "WebJSPlugin is a builtin plugin"
#endif

extern int ioGetMaxExtSemTableSize(void);
extern sqInt isCompiledMethod(sqInt objOop);


/*** Module.webJS (packaging/emscripten/host/web-js.js) ***
 *
 * Pointers arrive in JavaScript as BigInt in wasm64: Number() them.
 * HEAPU8 is read inside each body because memory growth replaces it.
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

EM_JS(int, js_bridge_invoke, (const char *req, int size), {
	try {
		if (!Module['webJS'] || !Module['webJS'].isAvailable) return -2;
		var start = Number(req);
		return Module['webJS'].invoke(HEAPU8.subarray(start, start + size));
	} catch (e) { err('webJS.invoke: ' + e); }
	return -1;
});

EM_JS(int, js_bridge_copy_reply, (char *to, int size), {
	try {
		if (!Module['webJS']) return -1;
		var start = Number(to);
		return Module['webJS'].copyReply(HEAPU8.subarray(start, start + size), true);
	} catch (e) { err('webJS.copyReply: ' + e); }
	return -1;
});

EM_JS(void, js_bridge_claim_reply, (void), {
	try {
		if (Module['webJS'] && Module['webJS'].claimReply) Module['webJS'].claimReply();
	} catch (e) { err('webJS.claimReply: ' + e); }
});

EM_JS(void, js_bridge_drop_reply, (void), {
	try {
		if (Module['webJS']) Module['webJS'].dropReply();
	} catch (e) { err('webJS.dropReply: ' + e); }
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


/*** Function Prototypes ***/
static const char *getModuleName(void);
static void primitiveJSClaimReply(void);
static void primitiveJSCopyReply(void);
static void primitiveJSDropReply(void);
static void primitiveJSInvoke(void);
static void primitiveJSIsAvailable(void);
static void primitiveJSNextEvent(void);
static void primitiveJSOpen(void);
static void primitiveJSRelease(void);
static sqInt setInterpreter(struct VirtualMachine *anInterpreter);


/*** Variables ***/
static struct VirtualMachine *interpreterProxy;
static const char *moduleName = "WebJSPlugin (i)";


static const char *
getModuleName(void)
{
	return moduleName;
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


/*	primitiveJSInvoke: requestByteArray

	Phase 1 of a synchronous JS bridge call: execute requestByteArray and
	buffer the binary TLV reply on the host, answering its byte length as a
	SmallInteger.  Performs zero Spur allocations so the VM can never retry
	the JS side effect on PrimErrNoMemory.  Fails with PrimErrUnsupported
	when the bridge is unavailable or PrimErrBadArgument on bad input. */

static void
primitiveJSInvoke(void)
{
	sqInt req;
	sqInt reqSize;
	int replySize;

	req = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isKindOfClass(req, interpreterProxy->classByteArray())
	 || isCompiledMethod(req)) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	reqSize = interpreterProxy->byteSizeOf(req);
	if (reqSize <= 0 || reqSize > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	replySize = js_bridge_invoke(interpreterProxy->firstIndexableField(req), (int)reqSize);
	if (replySize == -2) {
		interpreterProxy->primitiveFailFor(PrimErrUnsupported);
		return;
	}
	if (replySize < 0) {
		js_bridge_drop_reply();
		interpreterProxy->primitiveFailFor(PrimErrInappropriate);
		return;
	}
	interpreterProxy->popthenPush(2, interpreterProxy->integerObjectOf(replySize));
}


/*	primitiveJSCopyReply: destByteArray

	Phase 2 of a synchronous JS bridge call: copy the buffered reply into the
	caller-allocated mutable ByteArray, keeping any minted reply handles
	pending until primitiveJSClaimReply or primitiveJSDropReply. */

static void
primitiveJSCopyReply(void)
{
	sqInt dest;
	sqInt destSize;
	int copied;

	dest = interpreterProxy->stackValue(0);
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
	copied = js_bridge_copy_reply(interpreterProxy->firstIndexableField(dest), (int)destSize);
	if (copied < 0) {
		interpreterProxy->primitiveFailFor(PrimErrInappropriate);
		return;
	}
	interpreterProxy->popthenPush(2, interpreterProxy->integerObjectOf(copied));
}


/*	primitiveJSClaimReply

	Transfer ownership of any handles minted for the last reply to the
	Smalltalk JSObjects just decoded from it. */

static void
primitiveJSClaimReply(void)
{
	js_bridge_claim_reply();
	interpreterProxy->popthenPush(1, interpreterProxy->trueObject());
}


/*	primitiveJSDropReply

	Discard any buffered reply and release any unclaimed handles minted for it
	(called when Smalltalk allocation, decode, or process unwind fails). */

static void
primitiveJSDropReply(void)
{
	js_bridge_drop_reply();
	interpreterProxy->popthenPush(1, interpreterProxy->trueObject());
}


/*	primitiveJSRelease: handle epoch: epoch

	Release a JS handle from the host table if it belongs to epoch.  Answers
	true if released, false otherwise (unavailable, already released, or stale
	epoch).  Safe to call from Smalltalk finalization without failing. */

static void
primitiveJSRelease(void)
{
	sqInt handle, epoch;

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

	Pop the next queued event or control record into the caller-supplied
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


static sqInt
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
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
	{(void*)_m, "primitiveJSNextEvent\000\000", (void*)primitiveJSNextEvent},
	{(void*)_m, "primitiveJSOpen\000\377", (void*)primitiveJSOpen},
	{(void*)_m, "primitiveJSRelease\000\377", (void*)primitiveJSRelease},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{NULL, NULL, NULL}
};
