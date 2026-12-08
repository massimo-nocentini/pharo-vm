/* WebHostPlugin.c -- services of the web host to the image (Emscripten only)
 *
 * A builtin plugin, written by hand in the form Slang generates, so that the
 * build's void primitive trampolines (cmake/emscripten/genPrimitiveTable.cmake)
 * apply to its exports table as they do to the generated plugins'.
 *
 * The StackVM has no user interrupt of its own, so Stop in the browser (or any
 * host calling vm_interrupt() between slices) signals an external semaphore
 * that the image registered here.  A process of the image that waits on it at
 * userInterruptPriority interrupts whatever is running.
 *
 * SPIKE: the command channel.  JavaScript calls into the image through
 * Module.webChannel (packaging/emscripten/host/web-channel.js), whose queue
 * holds the calls; the image registers an external semaphore with
 * primitiveChannelOpen, takes the calls with primitiveChannelNext and
 * answers them with primitiveChannelReply (st/web-channel.st).
 */

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/*  The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions */

#define true 1
#define false 0
#define null 0

#include <limits.h>
#include <emscripten.h>

#if !defined(SQUEAK_BUILTIN_PLUGIN)
# error "WebHostPlugin is a builtin plugin"
#endif

extern int ioGetMaxExtSemTableSize(void);
extern sqInt isCompiledMethod(sqInt objOop);


/*** Module.webChannel (web-channel.js) ***
 *
 * A pointer reaches JavaScript as a BigInt in wasm64: Number() it.  HEAPU8 is
 * read in each body, since a memory growth renews it.  Nothing is thrown
 * through the interpreter.
 */
EM_JS(int, js_channel_open, (int semaphoreIndex), {
	try {
		return Module['webChannel'] ? Module['webChannel'].open(semaphoreIndex) : 0;
	} catch (e) { err('webChannel.open: ' + e); }
	return 0;
});

EM_JS(int, js_channel_next_size, (int callsToo), {
	try {
		return Module['webChannel'] ? Module['webChannel'].nextSize(!!callsToo) : -1;
	} catch (e) { err('webChannel.nextSize: ' + e); }
	return -1;
});

EM_JS(int, js_channel_next, (char *to, int size, int callsToo), {
	try {
		var start = Number(to);
		return Module['webChannel'].next(HEAPU8.subarray(start, start + size), !!callsToo);
	} catch (e) { err('webChannel.next: ' + e); }
	return -1;
});

EM_JS(int, js_channel_reply, (int id, int status, const char *bytes, int size), {
	try {
		var from = Number(bytes);
		return Module['webChannel'] ? Module['webChannel'].reply(id, status, HEAPU8.slice(from, from + size)) : 0;
	} catch (e) { err('webChannel.reply: ' + e); }
	return 0;
});


/*** Function Prototypes ***/
static const char *getModuleName(void);
static void primitiveChannelNext(void);
static void primitiveChannelOpen(void);
static void primitiveChannelReply(void);
static void primitiveIsAvailable(void);
static void primitiveMayWait(void);
static void primitiveSetInterruptSemaphore(void);
static sqInt setInterpreter(struct VirtualMachine *anInterpreter);


/*** Variables ***/
static struct VirtualMachine *interpreterProxy;
static const char *moduleName = "WebHostPlugin (i)";
static sqInt interruptSemaphoreIndex = 0;


/*	The module name is used to check, once a module is loaded, that it is the
	module that was asked for. */

static const char *
getModuleName(void)
{
	return moduleName;
}


/*	primitiveChannelNext: callsToo

	Take the next message of the command channel: answer it as a new
	ByteArray (kind, id little endian on 4 bytes, the bytes of the call), or
	nil when there is none: the next one signals the semaphore again.  The
	cancels come first; with callsToo false, only they come. */

static void
primitiveChannelNext(void)
{
	int size, callsToo;
	sqInt record;

	callsToo = interpreterProxy->stackValue(0) == interpreterProxy->trueObject();
	size = js_channel_next_size(callsToo);
	if (size < 0) {
		interpreterProxy->popthenPush(2, interpreterProxy->nilObject());
		return;
	}
	record = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classByteArray(), size);
	if (!record) {
		interpreterProxy->primitiveFailFor(PrimErrNoMemory);
		return;
	}
	if (js_channel_next(interpreterProxy->firstIndexableField(record), size, callsToo) != size) {
		interpreterProxy->primitiveFailFor(PrimErrGenericFailure);
		return;
	}
	interpreterProxy->popthenPush(2, record);
}


/*	primitiveChannelOpen: semaphoreIndex

	Register the external semaphore that a message of the command channel
	signals, 0 closes the channel.  Answer whether the host has a channel. */

static void
primitiveChannelOpen(void)
{
	sqInt semaphoreIndex;

	semaphoreIndex = interpreterProxy->stackIntegerValue(0);
	if (interpreterProxy->failed()
	 || semaphoreIndex < 0 || semaphoreIndex > ioGetMaxExtSemTableSize()) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	interpreterProxy->popthenPush(2, js_channel_open((int)semaphoreIndex)
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}


/*	primitiveChannelReply: id status: status bytes: aByteArray

	Answer the call id.  Answer whether somebody still waited for it (a call
	that timed out or was cancelled is not). */

static void
primitiveChannelReply(void)
{
	sqInt id, status, bytes;

	id = interpreterProxy->stackIntegerValue(2);
	status = interpreterProxy->stackIntegerValue(1);
	bytes = interpreterProxy->stackValue(0);
	if (interpreterProxy->failed()
	 || id < 1 || id > INT_MAX || status < 0 || status > 255
	 || !interpreterProxy->isKindOfClass(bytes, interpreterProxy->classByteArray())
	 || isCompiledMethod(bytes)
	 || interpreterProxy->byteSizeOf(bytes) > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	interpreterProxy->popthenPush(4, js_channel_reply((int)id, (int)status,
		interpreterProxy->firstIndexableField(bytes), (int)interpreterProxy->byteSizeOf(bytes))
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}


/*	Answer true: the image runs on the web host. */

static void
primitiveIsAvailable(void)
{
	interpreterProxy->popthenPush(1, interpreterProxy->trueObject());
}


/*	Answer whether a process may wait for the host: false inside an FFI
	callback, whose C frames keep the slice from ending, so that no event of
	the host would come. */

static void
primitiveMayWait(void)
{
	interpreterProxy->popthenPush(1, emscriptenCallbackDepth == 0
		? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}


/*	Remember the index of the external semaphore that vm_interrupt() signals;
	0 forgets it.  Answer the receiver.  The index must be a SmallInteger
	that signalSemaphoreWithIndex() takes as it is: it narrows the index to
	an int, so a larger one would signal another semaphore. */

static void
primitiveSetInterruptSemaphore(void)
{
	sqInt semaphoreIndex;

	semaphoreIndex = interpreterProxy->stackIntegerValue(0);
	if (interpreterProxy->failed()) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	if (semaphoreIndex < 0 || semaphoreIndex > INT_MAX) {
		interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		return;
	}
	interruptSemaphoreIndex = semaphoreIndex;
	interpreterProxy->pop(1);
}

static sqInt
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return ((interpreterProxy->majorVersion()) == (VM_PROXY_MAJOR))
	 && ((interpreterProxy->minorVersion()) >= (VM_PROXY_MINOR));
}


/*	Called by the host between slices: signal the interrupt semaphore, and
	answer whether there was one to signal (the image registered an index
	that the external semaphore table holds). */

EMSCRIPTEN_KEEPALIVE int
vm_interrupt(void)
{
	if (!interpreterProxy || !interruptSemaphoreIndex) {
		return false;
	}
	return interpreterProxy->signalSemaphoreWithIndex(interruptSemaphoreIndex) != 0;
}


static char _m[] = "WebHostPlugin";
void* WebHostPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "primitiveChannelNext\000\377", (void*)primitiveChannelNext},
	{(void*)_m, "primitiveChannelOpen\000\377", (void*)primitiveChannelOpen},
	{(void*)_m, "primitiveChannelReply\000\000", (void*)primitiveChannelReply},
	{(void*)_m, "primitiveIsAvailable\000\377", (void*)primitiveIsAvailable},
	{(void*)_m, "primitiveMayWait\000\377", (void*)primitiveMayWait},
	{(void*)_m, "primitiveSetInterruptSemaphore\000\377", (void*)primitiveSetInterruptSemaphore},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{NULL, NULL, NULL}
};
