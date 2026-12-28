/* GhosttyPlugin.c -- the VM side of the GhosttyPlugin: the module functions
 * and the primitives of the package GhosttyVT (the Smalltalk repository
 * ghostty.st), which call the engine (src/engine/gv*.c: libghostty-vt 1.1.0,
 * the pseudo-terminals and the painters) through gvEngine.h.  This is the only
 * file of the plugin that includes VM headers.  docs/Ghostty.md gives every
 * primitive with its arguments, answers and failures.
 *
 * Every primitive checks its arguments in the same order and fails at the
 * first wrong one, with nothing changed:
 *   1. the argument count                          PrimErrBadNumArgs
 *   2. the handle: a SmallInteger of the kind the   PrimErrBadArgument
 *      primitive takes, and alive                   PrimErrNotFound
 *   3. the classes of the objects, which are exact  PrimErrBadArgument
 *      (ByteArray, WordArray, Bitmap, ByteString
 *      for a path); one that the primitive writes
 *      differs from every other
 *   4. the ranges of the integers                   PrimErrBadArgument
 *      offsets and counts                           PrimErrBadIndex
 *   5. what the primitive writes is mutable         PrimErrNoModification
 *   6. and large enough                             PrimErrBadArgument
 * The limits come last (PrimErrLimitExceeded).  What libghostty-vt answers
 * (a GhosttyResult, -1 to -10) is an answer, not a failure, and so is what the
 * system answers for a program (a negative errno) and cairo for a painter (a
 * negative cairo_status_t).
 *
 * GC: the buffers belong to the image and are used only during the call.
 * Nothing allocates in the heap while a pointer into an object is held; the
 * three primitives that allocate (Info, ErrorString, Title) hold none and
 * change nothing, so the VM may collect and run them again after
 * PrimErrNoMemory.  Accessor depth 0 everywhere: no argument is an object
 * that holds others.
 *
 * It is a shared library only: the plugin is refused on Emscripten
 * (cmake/plugins.cmake).  The VM finds the entry points with dlsym, so this
 * target keeps the default visibility; the engine and the library export
 * nothing.
 */

#include <stdint.h>
#include <string.h>
#include <time.h>

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */
#include "pharovm/common/aio.h"

#include "gvEngine.h"

/* The VM's code, which virtualMachine.h does not name */
#ifndef PrimErrLimitExceeded
# define PrimErrLimitExceeded 15
#endif

#if defined(__APPLE__)
# define OS_NAME "macos"
#else
# define OS_NAME "linux"
#endif
#if defined(__aarch64__)
# define PLATFORM OS_NAME "-aarch64"
#else
# define PLATFORM OS_NAME "-x86_64"
#endif

/* Handles are SmallIntegers above 2^56: a 64-bit VM only (cmake refuses the
   plugin on 32-bit targets).  A C99 static assertion: */
typedef char gv_sqInt_must_have_64_bits[sizeof(sqInt) == 8 ? 1 : -1];

/* static: the VM itself defines a global interpreterProxy */
static struct VirtualMachine *interpreterProxy;

EXPORT(const char*) getModuleName(void);
EXPORT(sqInt) initialiseModule(void);
EXPORT(sqInt) primitiveCairoBind(void);
EXPORT(sqInt) primitiveErrorString(void);
EXPORT(sqInt) primitiveInfo(void);
EXPORT(sqInt) primitivePainterNew(void);
EXPORT(sqInt) primitivePainterPaint(void);
EXPORT(sqInt) primitivePtyClose(void);
EXPORT(sqInt) primitivePtyPid(void);
EXPORT(sqInt) primitivePtyPump(void);
EXPORT(sqInt) primitivePtyResize(void);
EXPORT(sqInt) primitivePtySignal(void);
EXPORT(sqInt) primitivePtySpawn(void);
EXPORT(sqInt) primitivePtyStatus(void);
EXPORT(sqInt) primitivePtyWrite(void);
EXPORT(sqInt) primitiveRelease(void);
EXPORT(sqInt) primitiveReleaseAll(void);
EXPORT(sqInt) primitiveTerminalFeed(void);
EXPORT(sqInt) primitiveTerminalFocus(void);
EXPORT(sqInt) primitiveTerminalFrame(void);
EXPORT(sqInt) primitiveTerminalIsHeld(void);
EXPORT(sqInt) primitiveTerminalKey(void);
EXPORT(sqInt) primitiveTerminalMouse(void);
EXPORT(sqInt) primitiveTerminalNew(void);
EXPORT(sqInt) primitiveTerminalPaste(void);
EXPORT(sqInt) primitiveTerminalResize(void);
EXPORT(sqInt) primitiveTerminalScroll(void);
EXPORT(sqInt) primitiveTerminalSetColors(void);
EXPORT(sqInt) primitiveTerminalTakeReply(void);
EXPORT(sqInt) primitiveTerminalTitle(void);
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter);
EXPORT(sqInt) shutdownModule(void);


/*** The module ***/

/* A seed that differs between loads and sessions, as the SQLitePlugin's */
static uint64_t
loadSeed(void)
{
	uint64_t z = (uint64_t)time(NULL) * 0x9E3779B97F4A7C15ull;
	int local = 0;

	z ^= (uint64_t)gvNow() << 17;
	z ^= (uint64_t)interpreterProxy->getThisSessionID() * 0xD6E8FEB86659FD93ull;
	z ^= (uint64_t)(uintptr_t)&interpreterProxy;
	z ^= (uint64_t)(uintptr_t)&local << 11;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	return z ^ (z >> 31);
}

/* What the engine calls: the VM's aio, whose handlers run on the VM thread
   while no primitive runs (or, on macOS, inside these calls) */
static void
hostSignal(int64_t semaphore)
{
	interpreterProxy->signalSemaphoreWithIndex((sqInt)semaphore);
}

static void
onReady(sqInt fd, void *data, int flag)
{
	(void)flag;
	gvReady((int)fd, data);
}

static void
hostEnable(int fd, void *data)
{
	aioEnable(fd, data, AIO_EXT);
}

static void
hostArm(int fd, int directions)
{
	aioHandle(fd, onReady, ((directions & GV_READ) != 0 ? AIO_R : 0) | ((directions & GV_WRITE) != 0 ? AIO_W : 0));
}

static void
hostDisable(int fd)
{
	aioDisable(fd);
}

/* The VM's loader, as the FFI uses it, so that both get the same library */
static void *
hostLoad(const char *path, size_t size)
{
	return interpreterProxy->ioLoadModuleOfLength(oopForPointer((void *)path), (sqInt)size);
}

static void *
hostFind(void *library, const char *name)
{
	return interpreterProxy->ioLoadSymbolOfLengthFromModule(oopForPointer((void *)name), (sqInt)strlen(name), library);
}

EXPORT(const char*)
getModuleName(void)
{
	return "GhosttyPlugin (e)";
}

EXPORT(sqInt)
initialiseModule(void)
{
	const gvHost host = {
		.seed = loadSeed(), .signal = hostSignal, .enable = hostEnable, .arm = hostArm, .disable = hostDisable,
		.load = hostLoad, .find = hostFind
	};

	gvEngineInit(&host);
	return 1;
}

/* Only at Smalltalk unloadModule:, never at exit.  0: the module stays (macOS,
   once a program was started) */
EXPORT(sqInt)
shutdownModule(void)
{
	return gvEngineShutdown();
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
	    && interpreterProxy->minorVersion() >= VM_PROXY_MINOR;
}


/*** Failures and answers ***/

#define SMALLINTEGER_MAX ((((sqInt)1) << 60) - 1)
#define SMALLINTEGER_MIN (-(((sqInt)1) << 60))

static sqInt
fail(sqInt code)
{
	return interpreterProxy->primitiveFailFor(code);
}

static sqInt
answer(sqInt oop)
{
	return interpreterProxy->methodReturnValue(oop);
}

static sqInt
answerBoolean(int value)
{
	return answer(value ? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}

/* What the engine answered: a number, or the failure of a GV_E_* code */
static sqInt
answerEngine(int64_t value)
{
	switch (value) {
	case GV_E_KIND:
	case GV_E_ARGUMENT: return fail(PrimErrBadArgument);
	case GV_E_INDEX: return fail(PrimErrBadIndex);
	case GV_E_NOTFOUND: return fail(PrimErrNotFound);
	case GV_E_UNSUPPORTED: return fail(PrimErrUnsupported);
	case GV_E_LIMIT: return fail(PrimErrLimitExceeded);
	case GV_E_NOMEM: return fail(PrimErrNoCMemory);
	case GV_E_CLOSED: return fail(PrimErrInappropriate);
	default: return answer(interpreterProxy->integerObjectOf((sqInt)value));
	}
}

/* A new instance, or 0 with the failure set */
static sqInt
instantiate(sqInt cls, size_t size)
{
	sqInt oop = interpreterProxy->instantiateClassindexableSize(cls, (sqInt)size);

	if (interpreterProxy->failed()) {
		return 0;
	}
	if (oop == 0) {
		fail(PrimErrNoMemory);
	}
	return oop;
}

static sqInt
bytesObject(sqInt cls, const void *bytes, size_t size)
{
	sqInt oop = instantiate(cls, size);

	if (oop != 0 && size != 0) {
		memcpy(interpreterProxy->firstIndexableField(oop), bytes, size);
	}
	return oop;
}

static sqInt
stringObject(const char *s)
{
	return bytesObject(interpreterProxy->classString(), s, strlen(s));
}

static sqInt
integerArray(const int64_t *values, size_t size)
{
	sqInt oop = instantiate(interpreterProxy->classArray(), size);
	size_t i;

	for (i = 0; oop != 0 && i < size; i++) {
		interpreterProxy->storePointerofObjectwithValue((sqInt)i, oop, interpreterProxy->integerObjectOf((sqInt)values[i]));
	}
	return oop;
}


/*** Arguments ***/

static int
argCount(int n)
{
	if (interpreterProxy->methodArgumentCount() != n) {
		fail(PrimErrBadNumArgs);
		return 0;
	}
	return 1;
}

/* Argument i, the first one 0 */
static sqInt
arg(int i)
{
	return interpreterProxy->stackValue(interpreterProxy->methodArgumentCount() - 1 - i);
}

/* A SmallInteger in lo .. hi into *value, or 0 */
static int
integerAt(int i, sqInt lo, sqInt hi, sqInt *value)
{
	sqInt oop = arg(i);

	if (!interpreterProxy->isIntegerObject(oop)) {
		return 0;
	}
	*value = interpreterProxy->integerValueOf(oop);
	return *value >= lo && *value <= hi;
}

static int
booleanAt(int i, int *value)
{
	sqInt oop = arg(i);

	*value = oop == interpreterProxy->trueObject();
	return *value || oop == interpreterProxy->falseObject();
}

static int
floatAt(int i, double *value)
{
	sqInt oop = arg(i);

	if (!interpreterProxy->isFloatObject(oop)) {
		return 0;
	}
	*value = interpreterProxy->floatValueOf(oop);
	return 1;
}

/* The indexable part of an object: bytes, or 32-bit words */
typedef struct {
	sqInt oop;
	void *base;
	size_t size;
} Buffer;

/* Argument i is a ByteArray, no subclass.  A forwarder is not one either:
   the failure makes the VM follow it and run the primitive again. */
static int
bytesAt(int i, Buffer *b)
{
	b->oop = arg(i);
	if (!interpreterProxy->isBytes(b->oop) || interpreterProxy->fetchClassOf(b->oop) != interpreterProxy->classByteArray()) {
		return 0;
	}
	b->base = interpreterProxy->firstIndexableField(b->oop);
	b->size = (size_t)interpreterProxy->byteSizeOf(b->oop);
	return 1;
}

static int
wordsOf(int i, const char *cls, Buffer *b)
{
	b->oop = arg(i);
	if (!interpreterProxy->isWords(b->oop) || !interpreterProxy->isMemberOf(b->oop, (char *)cls)) {
		return 0;
	}
	b->base = interpreterProxy->firstIndexableField(b->oop);
	b->size = (size_t)interpreterProxy->byteSizeOf(b->oop) / 4;
	return 1;
}

static int
wordsAt(int i, Buffer *b)
{
	return wordsOf(i, "WordArray", b);
}

static int
isReadOnly(const Buffer *b)
{
	return interpreterProxy->isOopImmutable(b->oop) != 0;
}

/* Argument i is a live object of kind, or NULL with the failure set */
static void *
objectAt(int i, int kind)
{
	void *object;
	sqInt handle;

	if (!integerAt(i, SMALLINTEGER_MIN, SMALLINTEGER_MAX, &handle)) {
		fail(PrimErrBadArgument);
		return NULL;
	}
	switch (gvFind((int64_t)handle, kind, &object)) {
	case 0: return object;
	case GV_E_NOTFOUND: fail(PrimErrNotFound); return NULL;
	default: fail(PrimErrBadArgument); return NULL;
	}
}

/* The first argument is a live terminal, or pseudo-terminal */
static gvTerm *
terminal(void)
{
	return objectAt(0, GV_KIND_TERMINAL);
}

static gvPty *
pty(void)
{
	return objectAt(0, GV_KIND_PTY);
}

/* Arguments 1 to 3 are bytes, start and count: count bytes from *data on, or
   0 with the failure set */
static int
bytesPart(const uint8_t **data, size_t *count)
{
	Buffer bytes;
	sqInt start, n;

	if (!bytesAt(1, &bytes)
	 || !integerAt(2, SMALLINTEGER_MIN, SMALLINTEGER_MAX, &start)
	 || !integerAt(3, SMALLINTEGER_MIN, SMALLINTEGER_MAX, &n)) {
		fail(PrimErrBadArgument);
		return 0;
	}
	if (start < 1 || n < 0 || (size_t)n > bytes.size || (size_t)(start - 1) > bytes.size - (size_t)n) {
		fail(PrimErrBadIndex);
		return 0;
	}
	*data = (const uint8_t *)bytes.base + start - 1;
	*count = (size_t)n;
	return 1;
}

/* Argument i is the name of a file: bytes, one at least, none of them 0 */
static int
nameAt(int i, Buffer *b)
{
	return bytesAt(i, b) && b->size != 0 && memchr(b->base, 0, b->size) == NULL;
}

/* Argument i is a block of strings that each end with a 0 */
static int
stringsAt(int i, Buffer *b)
{
	return bytesAt(i, b) && (b->size == 0 || ((const char *)b->base)[b->size - 1] == 0);
}


/*** Module ***/

/* { protocol. plugin version. ghostty version. platform.
     limits { cells. ptys. queue bytes. painters }.
     live { terminals. ptys. painters. children not reaped. replies dropped } } */
EXPORT(sqInt)
primitiveInfo(void)
{
	const int64_t limits[] = { GV_MAX_CELLS, GV_MAX_PTYS, GV_MAX_QUEUE, GV_MAX_PAINTERS };
	int64_t live[5];
	sqInt result, parts[6];
	int i;

	if (!argCount(0)) {
		return 0;
	}
	live[0] = gvLive(GV_KIND_TERMINAL);
	live[1] = gvLive(GV_KIND_PTY);
	live[2] = gvLive(GV_KIND_PAINTER);
	live[3] = gvChildren();
	live[4] = (int64_t)gvRepliesDropped();
	parts[0] = interpreterProxy->integerObjectOf(GV_PROTOCOL);
	/* (an allocation never moves an object: Spur's instantiate does not collect) */
	if (!(result = instantiate(interpreterProxy->classArray(), 6))
	 || !(parts[1] = stringObject(GV_VERSION))
	 || !(parts[2] = stringObject(gvLibraryVersion()))
	 || !(parts[3] = stringObject(PLATFORM))
	 || !(parts[4] = integerArray(limits, 4))
	 || !(parts[5] = integerArray(live, 5))) {
		return 0;
	}
	for (i = 0; i < 6; i++) {
		interpreterProxy->storePointerofObjectwithValue(i, result, parts[i]);
	}
	return answer(result);
}

/* errno */
EXPORT(sqInt)
primitiveErrorString(void)
{
	char text[256];
	sqInt code, result;

	if (!argCount(1)) {
		return 0;
	}
	if (!integerAt(0, 0, INT32_MAX, &code)) {
		return fail(PrimErrBadArgument);
	}
	result = stringObject(gvErrorString((int)code, text, sizeof text));
	return result != 0 ? answer(result) : 0;
}

/* a handle of any kind */
EXPORT(sqInt)
primitiveRelease(void)
{
	sqInt handle;
	int code;

	if (!argCount(1)) {
		return 0;
	}
	if (!integerAt(0, SMALLINTEGER_MIN, SMALLINTEGER_MAX, &handle)) {
		return fail(PrimErrBadArgument);
	}
	code = gvRelease((int64_t)handle);
	return code != 0 ? answerEngine(code) : answerBoolean(1);
}

EXPORT(sqInt)
primitiveReleaseAll(void)
{
	return argCount(0) ? answerEngine(gvReleaseAll()) : 0;
}


/*** Terminals ***/

/* columns rows cellWidth cellHeight scrollbackBytes */
EXPORT(sqInt)
primitiveTerminalNew(void)
{
	sqInt v[5];
	int i;

	if (!argCount(5)) {
		return 0;
	}
	for (i = 0; i < 5; i++) {
		if (!integerAt(i, i < 4 ? 1 : 0, i < 4 ? GV_MAX_SIDE : SMALLINTEGER_MAX, &v[i])) {
			return fail(PrimErrBadArgument);
		}
	}
	return answerEngine(gvTermNew(v[0], v[1], v[2], v[3], (uint64_t)v[4]));
}

/* t columns rows cellWidth cellHeight */
EXPORT(sqInt)
primitiveTerminalResize(void)
{
	gvTerm *t;
	sqInt v[4];
	int i;

	if (!argCount(5) || !(t = terminal())) {
		return 0;
	}
	for (i = 0; i < 4; i++) {
		if (!integerAt(i + 1, 1, GV_MAX_SIDE, &v[i])) {
			return fail(PrimErrBadArgument);
		}
	}
	return answerEngine(gvTermResize(t, v[0], v[1], v[2], v[3]));
}

/* t bytes start count: how many were fed, fewer than count when the time of
   one call is over; 0 inside a long repeat */
EXPORT(sqInt)
primitiveTerminalFeed(void)
{
	gvTerm *t;
	const uint8_t *data;
	size_t count;

	if (!argCount(4) || !(t = terminal()) || !bytesPart(&data, &count)) {
		return 0;
	}
	return answerEngine((int64_t)gvFeed(t, data, count, gvNow() + GV_FEED_BUDGET));
}

/* t into */
EXPORT(sqInt)
primitiveTerminalTakeReply(void)
{
	gvTerm *t;
	Buffer into;

	if (!argCount(2) || !(t = terminal())) {
		return 0;
	}
	if (!bytesAt(1, &into)) {
		return fail(PrimErrBadArgument);
	}
	if (isReadOnly(&into)) {
		return fail(PrimErrNoModification);
	}
	return answerEngine((int64_t)gvTermTakeReply(t, into.base, into.size));
}

/* t header grid dirtyRows clusters */
EXPORT(sqInt)
primitiveTerminalFrame(void)
{
	gvTerm *t;
	Buffer header, grid, dirtyRows, clusters;

	if (!argCount(5) || !(t = terminal())) {
		return 0;
	}
	if (!wordsAt(1, &header) || !wordsAt(2, &grid) || !wordsAt(3, &dirtyRows) || !bytesAt(4, &clusters)
	 || header.oop == grid.oop || header.oop == dirtyRows.oop || grid.oop == dirtyRows.oop) {
		return fail(PrimErrBadArgument);
	}
	if (isReadOnly(&header) || isReadOnly(&grid) || isReadOnly(&dirtyRows) || isReadOnly(&clusters)) {
		return fail(PrimErrNoModification);
	}
	if (header.size < GV_HEADER_WORDS) {
		return fail(PrimErrBadArgument);
	}
	return answerEngine(gvTermFrame(t, header.base, grid.base, grid.size, dirtyRows.base, dirtyRows.size,
		clusters.base, clusters.size));
}

/* t action key modifiers consumed text unshifted into */
EXPORT(sqInt)
primitiveTerminalKey(void)
{
	gvTerm *t;
	Buffer text, into;
	sqInt action, key, modifiers, consumed, unshifted;

	if (!argCount(8) || !(t = terminal())) {
		return 0;
	}
	if (!bytesAt(5, &text) || !bytesAt(7, &into) || text.oop == into.oop
	 || !integerAt(1, 0, INT32_MAX, &action) || !integerAt(2, 0, INT32_MAX, &key)
	 || !integerAt(3, 0, UINT16_MAX, &modifiers) || !integerAt(4, 0, UINT16_MAX, &consumed)
	 || !integerAt(6, 0, 0x10FFFF, &unshifted)) {
		return fail(PrimErrBadArgument);
	}
	if (isReadOnly(&into)) {
		return fail(PrimErrNoModification);
	}
	return answerEngine(gvTermKey(t, (int)action, (int)key, (uint32_t)modifiers, (uint32_t)consumed,
		text.base, text.size, (uint32_t)unshifted, into.base, into.size));
}

/* t action button modifiers anyPressed x y into */
EXPORT(sqInt)
primitiveTerminalMouse(void)
{
	gvTerm *t;
	Buffer into;
	sqInt action, button, modifiers;
	double x, y;
	int anyPressed;

	if (!argCount(8) || !(t = terminal())) {
		return 0;
	}
	if (!booleanAt(4, &anyPressed) || !floatAt(5, &x) || !floatAt(6, &y) || !bytesAt(7, &into)
	 || !integerAt(1, 0, INT32_MAX, &action) || !integerAt(2, 0, INT32_MAX, &button)
	 || !integerAt(3, 0, UINT16_MAX, &modifiers)) {
		return fail(PrimErrBadArgument);
	}
	if (isReadOnly(&into)) {
		return fail(PrimErrNoModification);
	}
	return answerEngine(gvTermMouse(t, (int)action, (int)button, (uint32_t)modifiers, anyPressed, x, y, into.base, into.size));
}

/* t text into */
EXPORT(sqInt)
primitiveTerminalPaste(void)
{
	gvTerm *t;
	Buffer text, into;

	if (!argCount(3) || !(t = terminal())) {
		return 0;
	}
	if (!bytesAt(1, &text) || !bytesAt(2, &into) || text.oop == into.oop) {
		return fail(PrimErrBadArgument);
	}
	if (isReadOnly(&into)) {
		return fail(PrimErrNoModification);
	}
	return answerEngine(gvTermPaste(t, text.base, text.size, into.base, into.size));
}

/* t gained into */
EXPORT(sqInt)
primitiveTerminalFocus(void)
{
	gvTerm *t;
	Buffer into;
	int gained;

	if (!argCount(3) || !(t = terminal())) {
		return 0;
	}
	if (!booleanAt(1, &gained) || !bytesAt(2, &into)) {
		return fail(PrimErrBadArgument);
	}
	if (isReadOnly(&into)) {
		return fail(PrimErrNoModification);
	}
	return answerEngine(gvTermFocus(t, gained, into.base, into.size));
}

/* t rows, or nil for the bottom */
EXPORT(sqInt)
primitiveTerminalScroll(void)
{
	gvTerm *t;
	sqInt rows;

	if (!argCount(2) || !(t = terminal())) {
		return 0;
	}
	if (arg(1) == interpreterProxy->nilObject()) {
		return answerEngine(gvTermScrollToBottom(t));
	}
	if (!integerAt(1, SMALLINTEGER_MIN, SMALLINTEGER_MAX, &rows)) {
		return fail(PrimErrBadArgument);
	}
	return answerEngine(gvTermScroll(t, rows));
}

/* t foreground background, 0xRRGGBB */
EXPORT(sqInt)
primitiveTerminalSetColors(void)
{
	gvTerm *t;
	sqInt foreground, background;

	if (!argCount(3) || !(t = terminal())) {
		return 0;
	}
	if (!integerAt(1, 0, 0xFFFFFF, &foreground) || !integerAt(2, 0, 0xFFFFFF, &background)) {
		return fail(PrimErrBadArgument);
	}
	return answerEngine(gvTermSetColors(t, (uint32_t)foreground, (uint32_t)background));
}

/* t */
EXPORT(sqInt)
primitiveTerminalTitle(void)
{
	gvTerm *t;
	const uint8_t *title = NULL;
	size_t size;
	sqInt result;

	if (!argCount(1) || !(t = terminal())) {
		return 0;
	}
	size = gvTermTitle(t, &title);
	result = bytesObject(interpreterProxy->classByteArray(), title, size);
	return result != 0 ? answer(result) : 0;
}

/* t */
EXPORT(sqInt)
primitiveTerminalIsHeld(void)
{
	gvTerm *t;

	if (!argCount(1) || !(t = terminal())) {
		return 0;
	}
	return answerBoolean(gvTermIsHeld(t));
}


/*** Pseudo-terminals and their programs ***/

/* Arguments i to i + 3: columns, rows, pixelWidth, pixelHeight (the kernel
   keeps 65535 pixels at most, of which gvSetSize takes care) */
static int
sizeAt(int i, int *size)
{
	sqInt v;
	int k;

	for (k = 0; k < 4; k++) {
		if (!integerAt(i + k, k < 2 ? 1 : 0, k < 2 ? GV_MAX_SIDE : INT32_MAX, &v)) {
			return 0;
		}
		size[k] = (int)v;
	}
	return 1;
}

/* path arguments environment directory columns rows pixelWidth pixelHeight
   semaphoreIndex */
EXPORT(sqInt)
primitivePtySpawn(void)
{
	Buffer path, arguments, environment, directory;
	gvProgram program;
	int size[4];
	sqInt semaphore;

	if (!argCount(9)) {
		return 0;
	}
	if (!nameAt(0, &path) || !stringsAt(1, &arguments) || arguments.size == 0
	 || !stringsAt(2, &environment) || !nameAt(3, &directory)
	 || !sizeAt(4, size) || !integerAt(8, 1, INT32_MAX, &semaphore)) {
		return fail(PrimErrBadArgument);
	}
	program = (gvProgram){
		.path = path.base, .pathSize = path.size,
		.arguments = arguments.base, .argumentsSize = arguments.size,
		.environment = environment.base, .environmentSize = environment.size,
		.directory = directory.base, .directorySize = directory.size,
		.columns = size[0], .rows = size[1], .pixelWidth = size[2], .pixelHeight = size[3]
	};
	return answerEngine(gvPtySpawn(&program, semaphore));
}

/* p t budget, microseconds: bytes fed << 2 | END 0, MORE 1, RETRY 2, WAIT 3 */
EXPORT(sqInt)
primitivePtyPump(void)
{
	gvPty *p;
	gvTerm *t;
	sqInt budget;

	if (!argCount(3) || !(p = pty()) || !(t = objectAt(1, GV_KIND_TERMINAL))) {
		return 0;
	}
	if (!integerAt(2, GV_MIN_BUDGET, GV_MAX_BUDGET, &budget)) {
		return fail(PrimErrBadArgument);
	}
	return answerEngine(gvPtyPump(p, t, budget));
}

/* p bytes start count: how many bytes wait */
EXPORT(sqInt)
primitivePtyWrite(void)
{
	gvPty *p;
	const uint8_t *data;
	size_t count;

	if (!argCount(4) || !(p = pty()) || !bytesPart(&data, &count)) {
		return 0;
	}
	return answerEngine(gvPtyWrite(p, data, count));
}

/* p columns rows pixelWidth pixelHeight */
EXPORT(sqInt)
primitivePtyResize(void)
{
	gvPty *p;
	int size[4];

	if (!argCount(5) || !(p = pty())) {
		return 0;
	}
	if (!sizeAt(1, size)) {
		return fail(PrimErrBadArgument);
	}
	return answerEngine(gvPtyResize(p, size[0], size[1], size[2], size[3]));
}

/* p signal */
EXPORT(sqInt)
primitivePtySignal(void)
{
	gvPty *p;
	sqInt number;

	if (!argCount(2) || !(p = pty())) {
		return 0;
	}
	if (!integerAt(1, 0, INT32_MAX, &number)) {
		return fail(PrimErrBadArgument);
	}
	return answerEngine(gvPtySignal(p, (int)number));
}

/* p: nil while it runs, 0 to 255 its exit status, 256 + a signal, -1 unknown */
EXPORT(sqInt)
primitivePtyStatus(void)
{
	gvPty *p;
	int status;

	if (!argCount(1) || !(p = pty())) {
		return 0;
	}
	status = gvPtyStatus(p);
	return status == GV_RUNNING ? answer(interpreterProxy->nilObject()) : answerEngine(status);
}

/* p */
EXPORT(sqInt)
primitivePtyClose(void)
{
	gvPty *p;

	if (!argCount(1) || !(p = pty())) {
		return 0;
	}
	gvPtyClose(p);
	return answerBoolean(1);
}

/* p */
EXPORT(sqInt)
primitivePtyPid(void)
{
	gvPty *p;

	if (!argCount(1) || !(p = pty())) {
		return 0;
	}
	return answerEngine(gvPtyPid(p));
}


/*** Painters ***/

/* libraryPath, a ByteString of 1 to 255 bytes: the version of cairo */
EXPORT(sqInt)
primitiveCairoBind(void)
{
	const char *path;
	sqInt oop, size;

	if (!argCount(1)) {
		return 0;
	}
	oop = arg(0);
	if (!interpreterProxy->isBytes(oop) || interpreterProxy->fetchClassOf(oop) != interpreterProxy->classString()) {
		return fail(PrimErrBadArgument);
	}
	path = interpreterProxy->firstIndexableField(oop);
	size = interpreterProxy->byteSizeOf(oop);
	/* (the VM's loader takes 255 bytes) */
	if (size < 1 || size > 255 || memchr(path, 0, (size_t)size) != NULL) {
		return fail(PrimErrBadArgument);
	}
	return answerEngine(gvCairoBind(path, (size_t)size));
}

/* family size metrics */
EXPORT(sqInt)
primitivePainterNew(void)
{
	Buffer family, metrics;
	double size;

	if (!argCount(3)) {
		return 0;
	}
	if (!nameAt(0, &family) || !floatAt(1, &size) || !wordsAt(2, &metrics)
	 || !(size >= GV_MIN_FONT && size <= GV_MAX_FONT)) {
		return fail(PrimErrBadArgument);
	}
	if (isReadOnly(&metrics)) {
		return fail(PrimErrNoModification);
	}
	if (metrics.size < 3) {
		return fail(PrimErrBadArgument);
	}
	return answerEngine(gvPainterNew(family.base, family.size, size, metrics.base));
}

/* g bits width height grid columns rows dirtyRows count clusters clusterBytes
   cursor */
EXPORT(sqInt)
primitivePainterPaint(void)
{
	gvPainter *p;
	Buffer bits, grid, dirtyRows, clusters, cursor;
	sqInt width, height, columns, rows, count, clusterBytes;
	gvPicture picture;

	if (!argCount(12) || !(p = objectAt(0, GV_KIND_PAINTER))) {
		return 0;
	}
	if (!wordsOf(1, "Bitmap", &bits) || !wordsAt(4, &grid) || !wordsAt(7, &dirtyRows) || !bytesAt(9, &clusters)
	 || !wordsAt(11, &cursor)
	 || !integerAt(2, 1, GV_MAX_SIDE, &width) || !integerAt(3, 1, GV_MAX_SIDE, &height)
	 || !integerAt(5, 1, GV_MAX_SIDE, &columns) || !integerAt(6, 1, GV_MAX_SIDE, &rows)
	 || !integerAt(8, SMALLINTEGER_MIN, SMALLINTEGER_MAX, &count)
	 || !integerAt(10, SMALLINTEGER_MIN, SMALLINTEGER_MAX, &clusterBytes)) {
		return fail(PrimErrBadArgument);
	}
	if (count < 0 || (size_t)count > dirtyRows.size || clusterBytes < 0 || (size_t)clusterBytes > clusters.size) {
		return fail(PrimErrBadIndex);
	}
	if (isReadOnly(&bits)) {
		return fail(PrimErrNoModification);
	}
	/* (the grid may be larger: gvTermFrame takes such a one) */
	if (bits.size != (size_t)width * (size_t)height || grid.size < (size_t)columns * (size_t)rows * GV_CELL_WORDS
	 || cursor.size < 4) {
		return fail(PrimErrBadArgument);
	}
	picture = (gvPicture){
		.grid = grid.base, .columns = (int)columns, .rows = (int)rows,
		.dirtyRows = dirtyRows.base, .count = (size_t)count,
		.clusters = clusters.base, .clusterBytes = (size_t)clusterBytes, .cursor = cursor.base
	};
	return answerEngine(gvPainterPaint(p, bits.base, (int)width, (int)height, &picture));
}

EXPORT(signed char) primitiveCairoBindAccessorDepth = 0;
EXPORT(signed char) primitiveErrorStringAccessorDepth = 0;
EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitivePainterNewAccessorDepth = 0;
EXPORT(signed char) primitivePainterPaintAccessorDepth = 0;
EXPORT(signed char) primitivePtyCloseAccessorDepth = 0;
EXPORT(signed char) primitivePtyPidAccessorDepth = 0;
EXPORT(signed char) primitivePtyPumpAccessorDepth = 0;
EXPORT(signed char) primitivePtyResizeAccessorDepth = 0;
EXPORT(signed char) primitivePtySignalAccessorDepth = 0;
EXPORT(signed char) primitivePtySpawnAccessorDepth = 0;
EXPORT(signed char) primitivePtyStatusAccessorDepth = 0;
EXPORT(signed char) primitivePtyWriteAccessorDepth = 0;
EXPORT(signed char) primitiveReleaseAccessorDepth = 0;
EXPORT(signed char) primitiveReleaseAllAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalFeedAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalFocusAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalFrameAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalIsHeldAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalKeyAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalMouseAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalNewAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalPasteAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalResizeAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalScrollAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalSetColorsAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalTakeReplyAccessorDepth = 0;
EXPORT(signed char) primitiveTerminalTitleAccessorDepth = 0;
