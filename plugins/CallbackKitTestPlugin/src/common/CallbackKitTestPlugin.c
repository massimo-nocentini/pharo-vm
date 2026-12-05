/* CallbackKitTestPlugin.c -- the test vehicle of the callback kit (Phase 2
 * SPEC 4.2, DC-15).  This is the skeleton of WP-D0: the cost probe of SPEC
 * 4.6, which measures one kit call before the kit is written.  WP-D1 moves
 * the op table, the ids, the request numbering and the switch into
 * plugins/CallbackKit (cbk.h, cbkGlue.h) and completes this plugin (callN,
 * callArgs, nest, depth) on top of it.
 *
 * The probe: primitiveProbeStep has the arity, the argument checks and the
 * answer of SQLitePlugin's primitiveStep, plus the op argument of DC-7:
 *
 *   CallbackKitTestPrimitives class>>primProbeStep: stmt into: values
 *       max: maxRows limits: limitsWords header: headerWords wide: wideProto
 *       op: anOpOrNil
 *
 * stmt is a probe statement of primitiveProbeOpen (a packed id, SPEC 5.3)
 * whose body calls back n times with the request {i} (i = 1 .. n, tag 1)
 * and checks that every answer is i.  With nil as the op, the primitive
 * runs only the checks and answers 101 (DONE) at once: the cost of today's
 * primitive.  With a CallbackKitOperation (the slot layout of SPEC 4.3) the
 * body runs on a coroutine stack of its own; each request is an Array made
 * in C on that stack and stored in the op with its tag and its sequence
 * number, then the stack switches back and the primitive answers the op.
 * The image evaluates the request (CallbackKitOperation>>run:, SPEC 4.3)
 * and sends the same primitive again, with every argument checked again,
 * which reads the answer and its sequence number from the op and switches
 * into the body.  At the end the header (read from op.buffers, R-K1) gets
 * the calls made, and the primitive answers 101 (or -3 aborted, -4 a wrong
 * answer).
 *
 * The coroutine is TimSort's switch (plugins/TimSortPlugin/src/coro: the
 * stacks of tsCoroPosix.c over tsCoroX64.c / tsCoroA64.c, Fibers on
 * Windows), compiled into this plugin with hidden visibility, 256 KiB per
 * stack (TS_CORO_STACK_SIZE, the test plugin's size of DC-9) and two stacks
 * cached.  Where it has no switch (Emscripten, 32-bit, a shadow stack, or
 * PHARO_CBK_BACKEND=none, DC-3) a call with an op fails with
 * PrimErrUnsupported; the nil path works everywhere.
 *
 * Proxy calls on the kit stack (R-K2): instantiateClassindexableSize,
 * storePointerofObjectwithValue, integerObjectOf only.  No oop is kept in C
 * across a switch: the op object of the current invocation is in a static
 * that the glue sets before every resume and clears after it. */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */

#include "tsCoro.h"			/* TS_CORO_SUPPORTED */
#if TS_CORO_SUPPORTED
# include "tsCoroSwitch.h"		/* ts_stack: TimSort's switch */
#endif

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

typedef char ckt_sqInt_must_have_64_bits[sizeof(sqInt) == 8 ? 1 : -1];

static struct VirtualMachine *interpreterProxy;
static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"CallbackKitTestPlugin (i)";
#else
	"CallbackKitTestPlugin (e)";
#endif

EXPORT(const char*) getModuleName(void);
EXPORT(sqInt) initialiseModule(void);
EXPORT(sqInt) primitiveCallbackClose(void);
EXPORT(sqInt) primitiveCallbackInfo(void);
EXPORT(sqInt) primitiveProbeClose(void);
EXPORT(sqInt) primitiveProbeOpen(void);
EXPORT(sqInt) primitiveProbeStep(void);
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter);
EXPORT(sqInt) shutdownModule(void);


/*** Constants ***/

/* The slots of a CallbackKitOperation (SPEC 4.3, DC-8), 0-based */
enum {
	OP_ID = 0, OP_PRIMITIVES, OP_BUFFERS, OP_REQUEST_TAG, OP_REQUEST_ARGS, OP_REQUEST_SEQ,
	OP_ANSWER, OP_ANSWER_SEQ, OP_WIDE_PROTO, OP_REGISTRY, OP_SESSION, OP_SLOTS
};
#define OP_LAYOUT_VERSION 1

/* The answers of a kit call (cbk.h of SPEC 4.2) */
enum { CBK_OK = 0, CBK_ABORT = 1, CBK_WRONG_THREAD = 3, CBK_TOO_DEEP = 4, CBK_BAD_ANSWER = 5, CBK_UNAVAILABLE = 6 };

/* The answers of the probe step (SQLite's codes where they exist) */
enum { STEP_DONE = 101, STEP_ABORTED = -3, STEP_BAD_ANSWER = -4 };

#define MAX_OPS 64			/* R-K9, DC-11 */
#define MAX_STATEMENTS 16
#define STACK_CACHE 2			/* DC-9 */
#define MAX_CALLS (((int64_t)1) << 40)


/*** Packed ids (SPEC 5.3): (1 << 56) | nonce16 << 40 | generation20 << 20 | index20 ***/

static uint64_t nonce;			/* 16 bits, drawn at load */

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

static int64_t
packId(uint32_t generation, uint32_t index)
{
	return (int64_t)((1ull << 56) | (nonce << 40) | ((uint64_t)(generation & 0xFFFFF) << 20) | (index & 0xFFFFF));
}

/* The index of id in a table of size entries whose generations are gens,
   or -1 */
static int
unpackId(int64_t id, const uint32_t *gens, const int *live, int size)
{
	uint64_t u = (uint64_t)id;
	uint32_t index = (uint32_t)(u & 0xFFFFF);

	if ((u >> 56) != 1 || ((u >> 40) & 0xFFFF) != nonce || index >= (uint32_t)size || !live[index]
	    || ((u >> 20) & 0xFFFFF) != (gens[index] & 0xFFFFF)) {
		return -1;
	}
	return (int)index;
}


/*** Probe statements ***/

typedef struct {
	int64_t calls;			/* the callbacks of one execution */
	int busy;			/* an op of it is live (R-K6) */
} Statement;

static Statement statements[MAX_STATEMENTS];
static uint32_t statementGens[MAX_STATEMENTS];
static int statementLive[MAX_STATEMENTS];


/*** Ops ***/

typedef struct {
	int64_t id;
	int statement;			/* index into statements */
	int64_t calls;			/* callbacks to make */
	int64_t made;			/* callbacks answered */
	int64_t seq;			/* the number of the pending request (DC-34) */
	int64_t answer;
	int answerOk;			/* the answer was a SmallInteger */
	int pending;			/* a request waits for its answer */
	int aborting;
	int finished;
	int result;
#if TS_CORO_SUPPORTED
	ts_stack *stack;
#endif
} Op;

static Op ops[MAX_OPS];
static uint32_t opGens[MAX_OPS];
static int opLive[MAX_OPS];
static int liveOps;
static uint64_t totalCalls, totalAborts;
static int backendCoroutine;		/* 1: the switch works here */
static sqInt currentOpOop;		/* the op object of the running invocation, else 0 */

#if TS_CORO_SUPPORTED
static ts_stack *stackCache[STACK_CACHE];
static int stacksCached;
#endif


/*** Arguments and answers (SQLitePlugin's glue helpers) ***/

static sqInt
fail(sqInt code)
{
	return interpreterProxy->primitiveFailFor(code);
}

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

static int
rangeAt(int i, sqInt lo, sqInt hi, sqInt *value)
{
	return smallIntegerAt(i, value) && *value >= lo && *value <= hi;
}

/* A live probe statement, as SQLite's handleAt */
static int
statementAt(int i, int *index)
{
	sqInt v;

	if (!smallIntegerAt(i, &v)) {
		fail(PrimErrBadArgument);
		return 0;
	}
	*index = unpackId((int64_t)v, statementGens, statementLive, MAX_STATEMENTS);
	if (*index < 0) {
		fail(PrimErrNotFound);
		return 0;
	}
	return 1;
}

typedef struct {
	sqInt oop;
	void *base;
	size_t units;
} Units;

/* A WordArray exactly, as SQLite's wordsAt */
static int
wordsAt(int i, Units *u)
{
	sqInt oop = arg(i);

	u->oop = oop;
	if (interpreterProxy->isIntegerObject(oop) || !interpreterProxy->isWords(oop)) {
		return 0;
	}
	u->units = (size_t)interpreterProxy->byteSizeOf(oop) / 4;
	u->base = interpreterProxy->firstIndexableField(oop);
	return (u->units == 0 || u->base != NULL) && interpreterProxy->isMemberOf(oop, (char *)"WordArray");
}

static int
isArray(sqInt oop)
{
	return !interpreterProxy->isIntegerObject(oop) && interpreterProxy->fetchClassOf(oop) == interpreterProxy->classArray();
}

/* An empty words object whose class is not Float nor String, as SQLite's
   wideProtoAt */
static int
wideProtoAt(int i, sqInt *cls)
{
	sqInt oop = arg(i);

	if (interpreterProxy->isIntegerObject(oop) || !interpreterProxy->isWords(oop)
	    || interpreterProxy->byteSizeOf(oop) != 0) {
		return 0;
	}
	*cls = interpreterProxy->fetchClassOf(oop);
	return *cls != interpreterProxy->classFloat() && *cls != interpreterProxy->classString();
}

static sqInt
answerInteger(int64_t value)
{
	return interpreterProxy->methodReturnValue(interpreterProxy->integerObjectOf((sqInt)value));
}

/* An op object: a pointer object with at least the slots of the layout */
static int
isOp(sqInt oop)
{
	return !interpreterProxy->isIntegerObject(oop) && interpreterProxy->isPointers(oop)
	    && interpreterProxy->slotSizeOf(oop) >= OP_SLOTS;
}


/*** The coroutine ***/

#if TS_CORO_SUPPORTED

/* The kit call, on the op's stack: the request {value} under tag, then back
   to the primitive, which answers the op; the next send of the primitive
   resumes here with the answer */
static int
kitCall(Op *c, int32_t tag, int64_t value, int64_t *answer)
{
	sqInt args;

	if (c->aborting) {
		return CBK_ABORT;
	}
	args = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), 1);
	if (args == 0 || interpreterProxy->failed()) {
		c->aborting = 1;
		return CBK_ABORT;
	}
	interpreterProxy->storePointerofObjectwithValue(0, args, interpreterProxy->integerObjectOf((sqInt)value));
	c->seq++;
	interpreterProxy->storePointerofObjectwithValue(OP_REQUEST_TAG, currentOpOop, interpreterProxy->integerObjectOf(tag));
	interpreterProxy->storePointerofObjectwithValue(OP_REQUEST_ARGS, currentOpOop, args);
	interpreterProxy->storePointerofObjectwithValue(OP_REQUEST_SEQ, currentOpOop, interpreterProxy->integerObjectOf((sqInt)c->seq));
	c->pending = 1;
	ts_stack_yield(c->stack);
	c->pending = 0;
	if (c->aborting) {
		return CBK_ABORT;
	}
	totalCalls++;
	if (!c->answerOk) {
		return CBK_BAD_ANSWER;
	}
	*answer = c->answer;
	return CBK_OK;
}

/* The body of a probe step: n callbacks of {i}, each answered i */
static void
probeMain(ts_stack *s)
{
	Op *c = s->job;
	int64_t i, a = 0;
	int rc = CBK_OK;

	for (i = 1; i <= c->calls; i++) {
		rc = kitCall(c, 1, i, &a);
		if (rc != CBK_OK) {
			break;
		}
		if (a != i) {
			rc = CBK_BAD_ANSWER;
			break;
		}
		c->made++;
	}
	c->result = rc == CBK_OK ? STEP_DONE : rc == CBK_ABORT ? STEP_ABORTED : STEP_BAD_ANSWER;
	if (rc == CBK_ABORT) {
		totalAborts++;
	}
	c->finished = 1;
}

static ts_stack *
stackGet(void)
{
	if (stacksCached > 0) {
		return stackCache[--stacksCached];
	}
	return ts_stack_new(probeMain);
}

static void
stackPut(ts_stack *s)
{
	if (stacksCached < STACK_CACHE) {
		stackCache[stacksCached++] = s;
	} else {
		ts_stack_delete(s);
	}
}

#endif /* TS_CORO_SUPPORTED */

static Op *
opNew(int statement)
{
	int k;

	for (k = 0; k < MAX_OPS; k++) {
		if (!opLive[k]) {
			Op *c = &ops[k];

			memset(c, 0, sizeof *c);
#if TS_CORO_SUPPORTED
			c->stack = stackGet();
			if (c->stack == NULL) {
				return NULL;
			}
			c->stack->job = c;
#endif
			opGens[k]++;
			opLive[k] = 1;
			liveOps++;
			c->id = packId(opGens[k], (uint32_t)k);
			c->statement = statement;
			c->calls = statements[statement].calls;
			statements[statement].busy = 1;
			return c;
		}
	}
	return NULL;
}

static void
opFree(Op *c)
{
	int k = (int)(c - ops);

#if TS_CORO_SUPPORTED
	if (c->stack) {
		stackPut(c->stack);
	}
#endif
	statements[c->statement].busy = 0;
	memset(c, 0, sizeof *c);
	opLive[k] = 0;
	liveOps--;
}

/* Runs the op until its next request or its end, the op object being oop */
static void
opResume(Op *c, sqInt oop)
{
#if TS_CORO_SUPPORTED
	currentOpOop = oop;
	ts_stack_resume(c->stack);
	currentOpOop = 0;
#else
	(void)c;
	(void)oop;
#endif
}


/*** The module ***/

EXPORT(const char*)
getModuleName(void)
{
	return moduleName;
}

EXPORT(sqInt)
initialiseModule(void)
{
	const char *backend = getenv("PHARO_CBK_BACKEND");

	nonce = loadSeed() & 0xFFFF;
#if TS_CORO_SUPPORTED
	backendCoroutine = ts_stack_setup(1);
#else
	backendCoroutine = 0;
#endif
	if (backend != NULL && strcmp(backend, "none") == 0) {
		backendCoroutine = 0;		/* DC-3 */
	}
	return 1;
}

/* Refused while an op is live: its stack runs this plugin's code */
EXPORT(sqInt)
shutdownModule(void)
{
	if (liveOps > 0) {
		return 0;
	}
#if TS_CORO_SUPPORTED
	while (stacksCached > 0) {
		ts_stack_delete(stackCache[--stacksCached]);
	}
#endif
	return 1;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
	    && interpreterProxy->minorVersion() >= VM_PROXY_MINOR;
}


/*** Primitives ***/

/*	primProbeOpen: calls
	A probe statement whose every execution calls back calls times
	(0 .. 2^40); answer its id */
EXPORT(sqInt)
primitiveProbeOpen(void)
{
	sqInt calls;
	int k;

	if (!argCount(1)) {
		return 0;
	}
	if (!rangeAt(0, 0, MAX_CALLS, &calls)) {
		return fail(PrimErrBadArgument);
	}
	for (k = 0; k < MAX_STATEMENTS; k++) {
		if (!statementLive[k]) {
			statementGens[k]++;
			statementLive[k] = 1;
			statements[k].calls = calls;
			statements[k].busy = 0;
			return answerInteger(packId(statementGens[k], (uint32_t)k));
		}
	}
	return fail(PrimErrNoCMemory);
}

/*	primProbeClose: stmt
	Frees the statement; refused while an op of it is live (R-K6) */
EXPORT(sqInt)
primitiveProbeClose(void)
{
	int k;

	if (!argCount(1) || !statementAt(0, &k)) {
		return 0;
	}
	if (statements[k].busy) {
		return fail(PrimErrInappropriate);
	}
	statementLive[k] = 0;
	return answerInteger(0);
}

/*	primProbeStep: stmt into: values max: maxRows limits: limitsWords
		header: headerWords wide: wideProto op: anOpOrNil
	SQLite step's arguments and checks (SQLitePlugin.c primitiveStep), and
	the op of DC-7.  Answers 101, -3 (aborted), -4 (a wrong answer), or the
	op while a request is pending. */
EXPORT(sqInt)
primitiveProbeStep(void)
{
	sqInt values, wideClass, maxRows, op, idOop, seqOop, ans, buffers;
	Units limits, header;
	uint32_t lim[8], out[10];
	size_t slots;
	int stmt, result;
	Op *c;

	if (!argCount(7) || !statementAt(0, &stmt)) {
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
	if (!rangeAt(2, 1, 4096, &maxRows) || lim[3] > 2 || lim[5] != 0 || lim[6] != 0 || lim[7] != 0) {
		return fail(PrimErrBadArgument);
	}
	if (interpreterProxy->isOopImmutable(values) || interpreterProxy->isOopImmutable(header.oop)) {
		return fail(PrimErrNoModification);
	}
	slots = (size_t)interpreterProxy->slotSizeOf(values);
	if ((uint64_t)maxRows > (uint64_t)slots || header.units < 10) {	/* one column */
		return fail(PrimErrBadArgument);
	}
	memset(out, 0, sizeof out);
	op = arg(6);
	if (op == interpreterProxy->nilObject()) {
		/* today's path: no kit */
		memcpy(header.base, out, sizeof out);
		return answerInteger(STEP_DONE);
	}
	if (!backendCoroutine) {
		return fail(PrimErrUnsupported);
	}
	if (!isOp(op) || op == values || op == header.oop || op == limits.oop || op == arg(5)) {
		return fail(PrimErrBadArgument);
	}
	idOop = interpreterProxy->fetchPointerofObject(OP_ID, op);
	if (!interpreterProxy->isIntegerObject(idOop)) {
		return fail(PrimErrBadArgument);
	}
	if (interpreterProxy->integerValueOf(idOop) == 0) {
		/* a fresh op: its destinations go into op.buffers */
		if (statements[stmt].busy) {
			return fail(PrimErrInappropriate);
		}
		buffers = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), 2);
		if (buffers == 0 || interpreterProxy->failed()) {
			return interpreterProxy->failed() ? 0 : fail(PrimErrNoMemory);
		}
		c = opNew(stmt);
		if (c == NULL) {
			return fail(liveOps >= MAX_OPS ? PrimErrNoCMemory : PrimErrNoMemory);	/* WP-D1: CBK_TOO_DEEP */
		}
		interpreterProxy->storePointerofObjectwithValue(0, buffers, values);
		interpreterProxy->storePointerofObjectwithValue(1, buffers, header.oop);
		interpreterProxy->storePointerofObjectwithValue(OP_BUFFERS, op, buffers);
		interpreterProxy->storePointerofObjectwithValue(OP_ID, op, interpreterProxy->integerObjectOf((sqInt)c->id));
	} else {
		/* a live op: the answer of its pending request */
		int k = unpackId((int64_t)interpreterProxy->integerValueOf(idOop), opGens, opLive, MAX_OPS);

		if (k < 0) {
			return fail(PrimErrNotFound);
		}
		c = &ops[k];
		if (c->statement != stmt || !c->pending) {
			return fail(PrimErrInappropriate);
		}
		seqOop = interpreterProxy->fetchPointerofObject(OP_ANSWER_SEQ, op);
		if (!interpreterProxy->isIntegerObject(seqOop) || (int64_t)interpreterProxy->integerValueOf(seqOop) != c->seq) {
			return fail(PrimErrInappropriate);
		}
		ans = interpreterProxy->fetchPointerofObject(OP_ANSWER, op);
		c->answerOk = interpreterProxy->isIntegerObject(ans);
		c->answer = c->answerOk ? (int64_t)interpreterProxy->integerValueOf(ans) : 0;
	}
	opResume(c, op);
	if (!c->finished) {
		return interpreterProxy->methodReturnValue(op);
	}
	/* the end: the header is the one of op.buffers (R-K1) */
	buffers = interpreterProxy->fetchPointerofObject(OP_BUFFERS, op);
	out[0] = (uint32_t)(c->made > UINT32_MAX ? UINT32_MAX : c->made);
	if (isArray(buffers) && interpreterProxy->slotSizeOf(buffers) == 2) {
		sqInt h = interpreterProxy->fetchPointerofObject(1, buffers);

		if (!interpreterProxy->isIntegerObject(h) && interpreterProxy->isWords(h)
		    && interpreterProxy->byteSizeOf(h) >= (sqInt)sizeof out) {
			memcpy(interpreterProxy->firstIndexableField(h), out, sizeof out);
		}
	}
	result = c->result;
	interpreterProxy->storePointerofObjectwithValue(OP_ID, op, interpreterProxy->integerObjectOf(0));
	interpreterProxy->storePointerofObjectwithValue(OP_BUFFERS, op, interpreterProxy->nilObject());
	opFree(c);
	return answerInteger(result);
}

/*	primCallbackClose: anOp
	Resumes a live op with aborts until its body returns, frees it and sets
	its id to 0; answers its result, or nil when it was not live
	(idempotent) */
EXPORT(sqInt)
primitiveCallbackClose(void)
{
	sqInt op, idOop;
	int k, result;
	Op *c;

	if (!argCount(1)) {
		return 0;
	}
	op = arg(0);
	if (!isOp(op)) {
		return fail(PrimErrBadArgument);
	}
	idOop = interpreterProxy->fetchPointerofObject(OP_ID, op);
	if (!interpreterProxy->isIntegerObject(idOop)) {
		return fail(PrimErrBadArgument);
	}
	k = unpackId((int64_t)interpreterProxy->integerValueOf(idOop), opGens, opLive, MAX_OPS);
	if (k < 0) {
		return interpreterProxy->methodReturnValue(interpreterProxy->nilObject());
	}
	c = &ops[k];
	c->aborting = 1;
	while (!c->finished) {
		opResume(c, op);
	}
	result = c->result;
	interpreterProxy->storePointerofObjectwithValue(OP_ID, op, interpreterProxy->integerObjectOf(0));
	interpreterProxy->storePointerofObjectwithValue(OP_BUFFERS, op, interpreterProxy->nilObject());
	opFree(c);
	return answerInteger(result);
}

/*	primCallbackInfo
	{backend name. live ops. max live ops. calls. aborts. stack size.
	 op layout version} */
EXPORT(sqInt)
primitiveCallbackInfo(void)
{
	const char *name = backendCoroutine ? "coroutine" : "none";
	sqInt info, str;
	size_t n = strlen(name);

	if (!argCount(0)) {
		return 0;
	}
	str = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classString(), (sqInt)n);
	if (str == 0 || interpreterProxy->failed()) {
		return interpreterProxy->failed() ? 0 : fail(PrimErrNoMemory);
	}
	memcpy(interpreterProxy->firstIndexableField(str), name, n);
	interpreterProxy->pushRemappableOop(str);
	info = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), 7);
	str = interpreterProxy->popRemappableOop();
	if (info == 0 || interpreterProxy->failed()) {
		return interpreterProxy->failed() ? 0 : fail(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(0, info, str);
	interpreterProxy->storePointerofObjectwithValue(1, info, interpreterProxy->integerObjectOf(liveOps));
	interpreterProxy->storePointerofObjectwithValue(2, info, interpreterProxy->integerObjectOf(MAX_OPS));
	interpreterProxy->storePointerofObjectwithValue(3, info, interpreterProxy->integerObjectOf((sqInt)totalCalls));
	interpreterProxy->storePointerofObjectwithValue(4, info, interpreterProxy->integerObjectOf((sqInt)totalAborts));
#if TS_CORO_SUPPORTED
	interpreterProxy->storePointerofObjectwithValue(5, info, interpreterProxy->integerObjectOf(TS_CORO_STACK_SIZE));
#else
	interpreterProxy->storePointerofObjectwithValue(5, info, interpreterProxy->integerObjectOf(0));
#endif
	interpreterProxy->storePointerofObjectwithValue(6, info, interpreterProxy->integerObjectOf(OP_LAYOUT_VERSION));
	return interpreterProxy->methodReturnValue(info);
}


#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "CallbackKitTestPlugin";
void* CallbackKitTestPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveCallbackClose\000\000", (void*)primitiveCallbackClose},
	{(void*)_m, "primitiveCallbackInfo\000\000", (void*)primitiveCallbackInfo},
	{(void*)_m, "primitiveProbeClose\000\000", (void*)primitiveProbeClose},
	{(void*)_m, "primitiveProbeOpen\000\000", (void*)primitiveProbeOpen},
	{(void*)_m, "primitiveProbeStep\000\000", (void*)primitiveProbeStep},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule\000\377", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* ifdef SQ_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveCallbackCloseAccessorDepth = 0;
EXPORT(signed char) primitiveCallbackInfoAccessorDepth = 0;
EXPORT(signed char) primitiveProbeCloseAccessorDepth = 0;
EXPORT(signed char) primitiveProbeOpenAccessorDepth = 0;
EXPORT(signed char) primitiveProbeStepAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
