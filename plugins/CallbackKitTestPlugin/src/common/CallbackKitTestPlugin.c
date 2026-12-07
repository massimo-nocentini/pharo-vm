/* CallbackKitTestPlugin.c -- the test vehicle of the callback kit (Phase 2
 * SPEC 4.2, DC-15, DC-16): primitives whose bodies call back through
 * plugins/CallbackKit, for the kit's C tests (tests/kittest.c drives them
 * over a fake VM), the image's CallbackKit-Tests and -Benchmarks
 * (vm-plugins-primitives.st), and the proofs of WP-D1 on the real VMs
 * (tests/kitstack.st).  Natively an external plugin; on Emscripten a
 * builtin whose operations all fail with PrimErrUnsupported (the kit has no
 * backend there: CallbackKitUnavailable in the image).
 *
 * Every primitive that calls back takes a CallbackKitOperation as its last
 * argument (DC-7) and is run by CallbackKitOperation>>run: (SPEC 4.3): it
 * answers the op while a request waits for its answer.  Requests carry the
 * tag given (the image's registry index of the block).  Accessor depth 2
 * (op, its slots, op.buffers' slots), so that a destination or an answer
 * forwarded by a become: during a callback is followed and the primitive
 * run again (cbkGlue.c).
 *
 *   primCallN: n tag: tag op: op
 *       n callbacks (0 .. 2^40) of {i}, i = 1 .. n, each answering an
 *       Integer of int64; answers the sum of the answers (wrapping).  The
 *       kit call of the benchmarks (M1).
 *   primCallArgs: case tag: tag accept: accept op: op
 *       one callback with the values of case (0: every kind of cbk_value
 *       with its edges, the list of kitCases below; 1: none; 2: an INTS of
 *       1000 int64s; 3: 300 LATIN1 strings), answered with any value of a
 *       kind in accept (a set of 1 << cbk_kind); answers {kind. value}: the
 *       C value of the answer converted back into an object (the round trip
 *       of both conversions).
 *   primNest: depth fanout: k tag: tag op: op
 *       k callbacks of {depth. j}, j = 1 .. k, whose answers (Integers) it
 *       sums; the block may run primNest: again (a nested operation)
 *   primDepth: bytes tag: tag op: op
 *       recurses in C down to about bytes of its stack (at most the stack
 *       size less 32 KiB), calls back {bytes} at the bottom (proxy calls
 *       there), and answers {answer. stack bytes used. stack size}
 *   primSink: n into: values tag: tag every: k bigBytes: b op: op
 *       writes n new objects into values (a destination kept in op.buffers
 *       and re-read for every element: R-K1), on the operation's stack: a
 *       LargePositiveInteger 2^62 + i, a BoxedFloat64 i * 1e-300, a
 *       ByteString 's<i>' and an Array {i}, in turn; after every k elements
 *       it calls back {i. a ByteArray of b zero bytes} (the request made on
 *       the stack too: old space grows for a large b), whose answer must be
 *       i; answers n
 *   primWrongThread: tag op: op
 *       a thread calls cbk_call on the operation (CBK_WRONG_THREAD, the
 *       operation untouched), then the body calls back {2}; answers {the
 *       thread's status. the answer}
 *   primProbeOpen: calls / primProbeClose: stmt / primProbeStep: stmt
 *       into: values max: maxRows limits: limitsWords header: headerWords
 *       wide: wideProto op: anOpOrNil
 *       WP-D0's cost probe on the kit: the step has SQLitePlugin's
 *       primitiveStep arity, argument checks and answer; with nil as the op
 *       it answers 101 after the checks (today's primitive), else it calls
 *       back calls times ({i}, tag 1), the destinations values and header
 *       kept in op.buffers; a probe statement with a live op is busy
 *       (R-K6: its close is refused).  calls + 2^41 opens a timed
 *       statement, whose ops count cbk_image_us (cbk_set_timed), as
 *       SQLite's step will when a timeout: is set.
 *   primCallbackClose: op, primCallbackInfo, primCallbackResume: op answer:
 *       the kit's (CBK_PRIMITIVES): every kind above has a finish, so the
 *       image resumes its operations with the lighter resume.
 *
 * The code that runs on an operation's stack (the bodies) is between the
 * CBK_KIT_STACK_BEGIN and CBK_KIT_STACK_END markers: the kit's rules lane
 * checks its proxy calls (R-K2). */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */

#include "cbkGlue.h"

#if CBK_CORO_SUPPORTED
# if defined(_WIN32)
#  include <windows.h>
# else
#  include <pthread.h>
# endif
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
EXPORT(sqInt) primitiveCallArgs(void);
EXPORT(sqInt) primitiveCallbackClose(void);
EXPORT(sqInt) primitiveCallbackInfo(void);
EXPORT(sqInt) primitiveCallbackResume(void);
EXPORT(sqInt) primitiveCallN(void);
EXPORT(sqInt) primitiveDepth(void);
EXPORT(sqInt) primitiveNest(void);
EXPORT(sqInt) primitiveProbeClose(void);
EXPORT(sqInt) primitiveProbeOpen(void);
EXPORT(sqInt) primitiveProbeStep(void);
EXPORT(sqInt) primitiveSink(void);
EXPORT(sqInt) primitiveWrongThread(void);
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter);
EXPORT(sqInt) shutdownModule(void);


/*** Constants ***/

#define STACK_SIZE (256 * 1024)		/* DC-9: the test plugin's stacks */
#define MAX_CALLS (((int64_t)1) << 40)
#define MAX_STATEMENTS 16
#define SMALLINTEGER_MAX ((((sqInt)1) << 60) - 1)
#define SMALLINTEGER_MIN (-(((sqInt)1) << 60))

/* The answers of the probe step (SQLite's codes where they exist) */
enum { STEP_DONE = 101, STEP_ABORTED = -3, STEP_BAD_ANSWER = -4 };


/*** Arguments and answers ***/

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

static int
isArray(sqInt oop)
{
	return interpreterProxy->isPointers(oop) && interpreterProxy->fetchClassOf(oop) == interpreterProxy->classArray();
}

/* An Integer of value (a LargeInteger beyond SmallInteger), or 0 */
static sqInt
integerOf(int64_t value)
{
	cbk_value v;

	v.kind = CBK_INT;
	v.u.i = value;
	return cbk_object_of(&v);
}

static sqInt
answerInteger(int64_t value)
{
	cbk_value v;
	sqInt oop;

	v.kind = CBK_INT;
	v.u.i = value;
	oop = cbk_object_of(&v);
	if (!oop) {
		return interpreterProxy->failed() ? 0 : fail(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(oop);
}

/* The op argument (the last): not nil (these primitives always call back) */
static int
opAt(int i)
{
	if (arg(i) == interpreterProxy->nilObject()) {
		fail(PrimErrBadArgument);
		return 0;
	}
	return 1;
}

/* After cbk_run: CBK_RUN_FAILED (answer 0: the failure is set),
   CBK_RUN_PENDING (answer the op) */
static int
runOver(sqInt rc, sqInt *ret)
{
	if (rc == CBK_RUN_FAILED) {
		*ret = 0;
		return 1;
	}
	if (rc == CBK_RUN_PENDING) {
		*ret = cbk_return_pending(0);
		return 1;
	}
	return 0;
}


/*** The bodies (on the operations' stacks) ***/

/* CBK_KIT_STACK_BEGIN */

typedef struct {
	int32_t tag;
	int64_t n;
	int64_t sum;
} CallNState;

static int
callNBody(cbk_op *op, void *s)
{
	CallNState *st = s;
	cbk_value arg, answer;
	int64_t i;
	int rc;

	arg.kind = CBK_INT;
	for (i = 1; i <= st->n; i++) {
		arg.u.i = i;
		rc = cbk_call(op, st->tag, &arg, 1, CBK_ACCEPT(CBK_INT), &answer);
		if (rc != CBK_OK) {
			return rc;
		}
		st->sum = (int64_t)((uint64_t)st->sum + (uint64_t)answer.u.i);
	}
	return CBK_OK;
}

/* The values of primCallArgs: case 0 */
static const uint8_t utf8Wide[] = "h\xC3\xA9llo \xE2\x82\xAC \xF0\x9F\x98\x80";	/* héllo € 😀 */
static const uint8_t utf8Latin[] = "caf\xC3\xA9";				/* café: a ByteString */
static const uint8_t utf8Invalid[] = { 'a', 0xFF, 0xC3, 'b', 0xED, 0xA0, 0x80, 0xF4, 0x90, 0x80, 0x80, 0xC0, 0xAF };
static const uint8_t latin1[] = { 'c', 'a', 'f', 0xE9 };
static const uint32_t ucs4Wide[] = { 0x41, 0x10FFFF, 0x110000, 0xFFFFFFFFu, 0xD800 };
static const uint32_t ucs4Byte[] = { 0x41, 0xE9 };
static const uint8_t bytes3[] = { 0, 1, 255 };
static const int64_t ints4[] = { 0, -1, INT64_MAX, INT64_MIN, ((int64_t)1 << 60) - 1, -((int64_t)1 << 60), (int64_t)1 << 60 };

#define KIT_CASE0 29
#define KIT_CASE2 1000
#define KIT_CASE3 300

typedef struct {
	int32_t tag;
	int kase;
	uint32_t accept;
	int status;
	cbk_value answer;	/* points into the op's answer buffer: valid until cbk_release */
} CallArgsState;

static void
setCase0(cbk_value *v, double nan, double inf)
{
	int k = 0;

	memset(v, 0, KIT_CASE0 * sizeof *v);
	v[k++].kind = CBK_NIL;
	v[k].kind = CBK_BOOL; v[k++].u.i = 1;
	v[k].kind = CBK_BOOL; v[k++].u.i = 0;
	v[k].kind = CBK_INT; v[k++].u.i = 42;
	v[k].kind = CBK_INT; v[k++].u.i = INT64_MAX;
	v[k].kind = CBK_INT; v[k++].u.i = INT64_MIN;
	v[k].kind = CBK_INT; v[k++].u.i = ((int64_t)1 << 60) - 1;	/* the largest SmallInteger */
	v[k].kind = CBK_INT; v[k++].u.i = (int64_t)1 << 60;		/* the smallest LargePositiveInteger */
	v[k].kind = CBK_FLOAT; v[k++].u.d = 1.5;
	v[k].kind = CBK_FLOAT; v[k++].u.d = nan;
	v[k].kind = CBK_FLOAT; v[k++].u.d = inf;
	v[k].kind = CBK_FLOAT; v[k++].u.d = -inf;
	v[k].kind = CBK_FLOAT; v[k++].u.d = -0.0;
	v[k].kind = CBK_FLOAT; v[k++].u.d = 0.0;
	v[k].kind = CBK_FLOAT; v[k++].u.d = 1e300;			/* boxed */
	v[k].kind = CBK_UTF8; v[k].u.s.p = utf8Wide; v[k++].u.s.n = sizeof utf8Wide - 1;
	v[k].kind = CBK_UTF8; v[k].u.s.p = "ascii"; v[k++].u.s.n = 5;
	v[k].kind = CBK_UTF8; v[k].u.s.p = utf8Latin; v[k++].u.s.n = sizeof utf8Latin - 1;
	v[k].kind = CBK_UTF8; v[k].u.s.p = utf8Invalid; v[k++].u.s.n = sizeof utf8Invalid;
	v[k].kind = CBK_UTF8; v[k].u.s.p = ""; v[k++].u.s.n = 0;
	v[k].kind = CBK_LATIN1; v[k].u.s.p = latin1; v[k++].u.s.n = sizeof latin1;
	v[k].kind = CBK_LATIN1; v[k].u.s.p = ""; v[k++].u.s.n = 0;
	v[k].kind = CBK_UCS4; v[k].u.s.p = ucs4Wide; v[k++].u.s.n = 5;
	v[k].kind = CBK_UCS4; v[k].u.s.p = ucs4Byte; v[k++].u.s.n = 2;
	v[k].kind = CBK_UCS4; v[k].u.s.p = ucs4Byte; v[k++].u.s.n = 0;
	v[k].kind = CBK_BYTES; v[k].u.s.p = bytes3; v[k++].u.s.n = 3;
	v[k].kind = CBK_BYTES; v[k].u.s.p = bytes3; v[k++].u.s.n = 0;
	v[k].kind = CBK_INTS; v[k].u.s.p = ints4; v[k++].u.s.n = 7;
	v[k].kind = CBK_INTS; v[k].u.s.p = ints4; v[k++].u.s.n = 0;
}

static int
callArgsBody(cbk_op *op, void *s)
{
	CallArgsState *st = s;
	cbk_value args[KIT_CASE3];
	int64_t ints[KIT_CASE2];
	char names[KIT_CASE3][16];
	int n = 0, k;
	volatile double zero = 0.0;

	switch (st->kase) {
	case 0:
		setCase0(args, zero / zero, 1.0 / zero);
		n = KIT_CASE0;
		break;
	case 1:
		n = 0;
		break;
	case 2:
		for (k = 0; k < KIT_CASE2; k++) {
			ints[k] = (int64_t)k * 0x0123456789ABLL - (k % 2 ? INT64_MAX / 3 : 0);
		}
		args[0].kind = CBK_INTS;
		args[0].u.s.p = ints;
		args[0].u.s.n = KIT_CASE2;
		n = 1;
		break;
	default:
		for (k = 0; k < KIT_CASE3; k++) {
			snprintf(names[k], sizeof names[k], "a%d", k);
			args[k].kind = CBK_LATIN1;
			args[k].u.s.p = names[k];
			args[k].u.s.n = strlen(names[k]);
		}
		n = KIT_CASE3;
		break;
	}
	st->status = cbk_call(op, st->tag, args, n, st->accept, &st->answer);
	return st->status;
}

typedef struct {
	int32_t tag;
	int64_t depth, fanout, sum;
} NestState;

static int
nestBody(cbk_op *op, void *s)
{
	NestState *st = s;
	cbk_value args[2], answer;
	int64_t j;
	int rc;

	args[0].kind = CBK_INT;
	args[0].u.i = st->depth;
	args[1].kind = CBK_INT;
	for (j = 1; j <= st->fanout; j++) {
		args[1].u.i = j;
		rc = cbk_call(op, st->tag, args, 2, CBK_ACCEPT(CBK_INT), &answer);
		if (rc != CBK_OK) {
			return rc;
		}
		st->sum += answer.u.i;
	}
	return CBK_OK;
}

typedef struct {
	int32_t tag;
	int64_t bytes;
	int64_t chunk;
	int64_t answer;
	size_t used;
} DepthState;

/* Recurses until about remaining bytes of the stack are used, then calls
   back; each frame keeps st->chunk bytes alive (a size the compiler cannot
   know: it cannot shrink the frame), their lowest and highest written,
   non-zero (the high-water mark sees them) */
static int
descend(cbk_op *op, DepthState *st, int64_t remaining)
{
	volatile unsigned char *frame = __builtin_alloca((size_t)st->chunk);
	cbk_value arg, answer;
	int rc;

	frame[0] = (unsigned char)(remaining | 1);
	frame[st->chunk - 1] = frame[0];
	if (remaining > st->chunk) {
		rc = descend(op, st, remaining - st->chunk);
		return rc + (frame[st->chunk - 1] != frame[0]);
	}
	arg.kind = CBK_INT;
	arg.u.i = st->bytes;
	rc = cbk_call(op, st->tag, &arg, 1, CBK_ACCEPT(CBK_INT), &answer);
	if (rc == CBK_OK) {
		st->answer = answer.u.i;
	}
	return rc;
}

static int
depthBody(cbk_op *op, void *s)
{
	DepthState *st = s;
	int rc = descend(op, st, st->bytes);

	st->used = cbk_stack_bytes_used(op);
	return rc;
}

typedef struct {
	int32_t tag;
	int64_t n, every, big, written;
} SinkState;

/* The element i (1-based) of primSink:, a new object, or 0 */
static sqInt
sinkElement(int64_t i)
{
	cbk_value v;
	char text[32];
	sqInt array;

	switch (i % 4) {
	case 1:
		v.kind = CBK_INT;
		v.u.i = ((int64_t)1 << 62) + i;
		return cbk_object_of(&v);
	case 2:
		v.kind = CBK_FLOAT;
		v.u.d = (double)i * 1e-300;
		return cbk_object_of(&v);
	case 3:
		snprintf(text, sizeof text, "s%lld", (long long)i);
		v.kind = CBK_LATIN1;
		v.u.s.p = text;
		v.u.s.n = strlen(text);
		return cbk_object_of(&v);
	default:
		array = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), 1);
		if (array == 0 || interpreterProxy->failed()) {
			return 0;
		}
		interpreterProxy->storePointerofObjectwithValue(0, array, interpreterProxy->integerObjectOf((sqInt)i));
		return array;
	}
}

static int
sinkBody(cbk_op *op, void *s)
{
	SinkState *st = s;
	cbk_value args[2], answer;
	unsigned char *zeros = NULL;
	sqInt values, element;
	int64_t i;
	int rc = CBK_OK;

	if (st->big > 0 && (zeros = calloc(1, (size_t)st->big)) == NULL) {
		cbk_abort(op, PrimErrNoCMemory);
		return CBK_ABORT;
	}
	for (i = 1; i <= st->n; i++) {
		element = sinkElement(i);
		if (!element) {
			cbk_abort_no_room(op, 64);	/* (the primitive answers the op: the image makes room) */
			rc = CBK_ABORT;
			break;
		}
		/* the destination, re-read from op.buffers for every element */
		values = cbk_destination(op, 0);
		if (!interpreterProxy->isPointers(values) || interpreterProxy->slotSizeOf(values) < st->n) {
			cbk_abort(op, PrimErrBadArgument);
			rc = CBK_ABORT;
			break;
		}
		interpreterProxy->storePointerofObjectwithValue((sqInt)(i - 1), values, element);
		st->written = i;
		if (st->every > 0 && i % st->every == 0) {
			args[0].kind = CBK_INT;
			args[0].u.i = i;
			args[1].kind = CBK_BYTES;
			args[1].u.s.p = zeros;
			args[1].u.s.n = (size_t)(st->big > 0 ? st->big : 0);
			rc = cbk_call(op, st->tag, args, 2, CBK_ACCEPT(CBK_INT), &answer);
			if (rc != CBK_OK) {
				break;
			}
			if (answer.u.i != i) {
				rc = CBK_BAD_ANSWER;
				break;
			}
		}
	}
	free(zeros);
	return rc;
}

typedef struct {
	int32_t tag;
	int threadStatus;
	int64_t answer;
	cbk_op *op;
} WrongThreadState;

#if CBK_CORO_SUPPORTED
# if defined(_WIN32)
static DWORD WINAPI
otherThread(LPVOID p)
# else
static void *
otherThread(void *p)
# endif
{
	WrongThreadState *st = p;
	cbk_value arg, answer;

	arg.kind = CBK_INT;
	arg.u.i = 1;
	st->threadStatus = cbk_call(st->op, st->tag, &arg, 1, CBK_ACCEPT(CBK_INT), &answer);
# if defined(_WIN32)
	return 0;
# else
	return NULL;
# endif
}
#endif

static int
wrongThreadBody(cbk_op *op, void *s)
{
	WrongThreadState *st = s;
	cbk_value arg, answer;
	int rc;

	st->op = op;
	st->threadStatus = -1;
#if CBK_CORO_SUPPORTED
# if defined(_WIN32)
	{
		HANDLE t = CreateThread(NULL, 0, otherThread, st, 0, NULL);

		if (t != NULL) {
			WaitForSingleObject(t, INFINITE);
			CloseHandle(t);
		}
	}
# else
	{
		pthread_t t;

		if (pthread_create(&t, NULL, otherThread, st) == 0) {
			pthread_join(t, NULL);
		}
	}
# endif
#endif
	arg.kind = CBK_INT;
	arg.u.i = 2;
	rc = cbk_call(op, st->tag, &arg, 1, CBK_ACCEPT(CBK_INT), &answer);
	if (rc == CBK_OK) {
		st->answer = answer.u.i;
	}
	return rc;
}

/* The probe statement's body: calls callbacks of {i}, tag 1, each answered
   i */
typedef struct {
	int statement;
	int timed;
	int64_t calls, made;
} ProbeState;

static int
probeBody(cbk_op *op, void *s)
{
	ProbeState *st = s;
	cbk_value arg, answer;
	int64_t i;
	int rc;

	if (st->timed) {
		cbk_set_timed(op, 1);
	}
	arg.kind = CBK_INT;
	for (i = 1; i <= st->calls; i++) {
		arg.u.i = i;
		rc = cbk_call(op, 1, &arg, 1, CBK_ACCEPT(CBK_INT), &answer);
		if (rc != CBK_OK) {
			return rc == CBK_ABORT ? STEP_ABORTED : STEP_BAD_ANSWER;
		}
		if (answer.u.i != i) {
			return STEP_BAD_ANSWER;
		}
		st->made++;
	}
	return STEP_DONE;
}

/* CBK_KIT_STACK_END */


/*** Kinds ***/

/* The ends of the primitives (after cbk_run answered CBK_RUN_DONE), shared
   with the kit's resume primitive (the kinds' finish, SPEC 4.6) */
static int64_t callNFinish(int64_t opIndex, int result);
static int64_t callArgsFinish(int64_t opIndex, int result);
static int64_t nestFinish(int64_t opIndex, int result);
static int64_t depthFinish(int64_t opIndex, int result);
static int64_t sinkFinish(int64_t opIndex, int result);
static int64_t wrongThreadFinish(int64_t opIndex, int result);
static int64_t probeFinish(int64_t opIndex, int result);

static const cbk_kind_config callNKind = { "test callN", STACK_SIZE, sizeof(CallNState), 0, 0, NULL, callNFinish };
static const cbk_kind_config callArgsKind = {
	"test callArgs", STACK_SIZE, sizeof(CallArgsState), 0, 0, NULL, callArgsFinish
};
static const cbk_kind_config nestKind = { "test nest", STACK_SIZE, sizeof(NestState), 0, 0, NULL, nestFinish };
static const cbk_kind_config depthKind = { "test depth", STACK_SIZE, sizeof(DepthState), 0, 0, NULL, depthFinish };
/* The sink's destination before a resume (VM stack): still a mutable
   Array of at least n slots, as primitiveSink's first send accepted it */
static int
sinkDestinationsValid(const void *state, int64_t buffers, int64_t wideProto)
{
	const SinkState *st = state;
	sqInt values = interpreterProxy->fetchPointerofObject(0, (sqInt)buffers);

	(void)wideProto;
	return isArray(values) && !interpreterProxy->isOopImmutable(values)
	       && (int64_t)interpreterProxy->slotSizeOf(values) >= st->n;
}

static const cbk_kind_config sinkKind = {
	"test sink", STACK_SIZE, sizeof(SinkState), 1u << 1, 0, sinkDestinationsValid, sinkFinish
};
static const cbk_kind_config wrongThreadKind = {
	"test wrong thread", STACK_SIZE, sizeof(WrongThreadState), 0, 0, NULL, wrongThreadFinish
};
static const cbk_kind_config probeKind = {
	"test probe step", STACK_SIZE, sizeof(ProbeState), (1u << 1) | (1u << 4), 0, NULL, probeFinish
};
static const cbk_kind_config *const allKinds[] = {
	&callNKind, &callArgsKind, &nestKind, &depthKind, &sinkKind, &wrongThreadKind, &probeKind
};


/*** Probe statements ***/

static int64_t statementCalls[MAX_STATEMENTS];
static int statementTimed[MAX_STATEMENTS];
static uint32_t statementGens[MAX_STATEMENTS];
static int statementLive[MAX_STATEMENTS];
static uint64_t statementNonce;

static int64_t
statementId(int k)
{
	return (int64_t)(((uint64_t)1 << 56) | (statementNonce << 40) | ((uint64_t)(statementGens[k] & 0xFFFFF) << 20) | (uint64_t)k);
}

/* A live probe statement at argument i into *k (its handle is its id) */
static int
statementAt(int i, int *k)
{
	sqInt v;
	uint64_t u;

	if (!smallIntegerAt(i, &v)) {
		fail(PrimErrBadArgument);
		return 0;
	}
	u = (uint64_t)v;
	*k = (int)(u & 0xFFFFF);
	if ((u >> 56) != 1 || ((u >> 40) & 0xFFFF) != statementNonce || *k >= MAX_STATEMENTS || !statementLive[*k]
	    || ((u >> 20) & 0xFFFFF) != (statementGens[*k] & 0xFFFFF)) {
		fail(PrimErrNotFound);
		return 0;
	}
	return 1;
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
	statementNonce = ((uint64_t)time(NULL) ^ (uint64_t)clock() ^ (uint64_t)(uintptr_t)&statementNonce) & 0xFFFF;
	cbk_declare_kinds(allKinds, (int)(sizeof allKinds / sizeof allKinds[0]));
	return 1;
}

/* Refused while an operation is live: its stack runs this plugin's code */
EXPORT(sqInt)
shutdownModule(void)
{
	return cbk_shutdown();
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	if (interpreterProxy->majorVersion() != VM_PROXY_MAJOR || interpreterProxy->minorVersion() < VM_PROXY_MINOR) {
		return 0;
	}
	return cbk_init(interpreterProxy);
}

CBK_PRIMITIVES


/*** Primitives ***/

/*	primCallN: n tag: tag op: op */
EXPORT(sqInt)
primitiveCallN(void)
{
	CallNState st;
	sqInt n, tag, ret;
	int result;

	if (!argCount(3) || !opAt(2)) {
		return 0;
	}
	if (!rangeAt(0, 0, MAX_CALLS, &n) || !rangeAt(1, INT32_MIN, INT32_MAX, &tag)) {
		return fail(PrimErrBadArgument);
	}
	memset(&st, 0, sizeof st);
	st.n = n;
	st.tag = (int32_t)tag;
	if (runOver(cbk_run(&callNKind, 0, 0, callNBody, &st, &result), &ret)) {
		return ret;
	}
	return (sqInt)callNFinish(0, result);
}

static int64_t
callNFinish(int64_t opIndex, int result)
{
	CallNState st = *(CallNState *)cbk_state(cbk_finished());

	(void)opIndex;
	cbk_release();
	if (result != CBK_OK) {
		return fail(PrimErrInappropriate);
	}
	return answerInteger(st.sum);
}

/*	primCallArgs: case tag: tag accept: accept op: op */
EXPORT(sqInt)
primitiveCallArgs(void)
{
	CallArgsState st;
	sqInt kase, tag, accept, ret;
	int result;

	if (!argCount(4) || !opAt(3)) {
		return 0;
	}
	if (!rangeAt(0, 0, 3, &kase) || !rangeAt(1, INT32_MIN, INT32_MAX, &tag)
	    || !rangeAt(2, 0, CBK_ACCEPT_ANY, &accept)) {
		return fail(PrimErrBadArgument);
	}
	memset(&st, 0, sizeof st);
	st.kase = (int)kase;
	st.tag = (int32_t)tag;
	st.accept = (uint32_t)accept;
	if (runOver(cbk_run(&callArgsKind, 0, 0, callArgsBody, &st, &result), &ret)) {
		return ret;
	}
	return (sqInt)callArgsFinish(0, result);
}

static int64_t
callArgsFinish(int64_t opIndex, int result)
{
	CallArgsState *f = cbk_state(cbk_finished());
	sqInt pair, value;

	(void)opIndex;
	if (result != CBK_OK) {
		cbk_release();
		return fail(PrimErrInappropriate);
	}
	/* the answer back into an object (its bytes are the op's until the release) */
	if (!(value = cbk_object_of(&f->answer))
	    || !(pair = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), 2))
	    || interpreterProxy->failed()) {
		cbk_release();
		return interpreterProxy->failed() ? 0 : fail(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(0, pair, interpreterProxy->integerObjectOf(f->answer.kind));
	interpreterProxy->storePointerofObjectwithValue(1, pair, value);
	cbk_release();
	return interpreterProxy->methodReturnValue(pair);
}

/*	primNest: depth fanout: k tag: tag op: op */
EXPORT(sqInt)
primitiveNest(void)
{
	NestState st;
	sqInt depth, fanout, tag, ret;
	int result;

	if (!argCount(4) || !opAt(3)) {
		return 0;
	}
	if (!rangeAt(0, 0, 1 << 20, &depth) || !rangeAt(1, 0, 1 << 20, &fanout)
	    || !rangeAt(2, INT32_MIN, INT32_MAX, &tag)) {
		return fail(PrimErrBadArgument);
	}
	memset(&st, 0, sizeof st);
	st.depth = depth;
	st.fanout = fanout;
	st.tag = (int32_t)tag;
	if (runOver(cbk_run(&nestKind, 0, 0, nestBody, &st, &result), &ret)) {
		return ret;
	}
	return (sqInt)nestFinish(0, result);
}

static int64_t
nestFinish(int64_t opIndex, int result)
{
	NestState st = *(NestState *)cbk_state(cbk_finished());

	(void)opIndex;
	cbk_release();
	if (result != CBK_OK) {
		return fail(PrimErrInappropriate);
	}
	return answerInteger(st.sum);
}

/*	primDepth: bytes tag: tag op: op */
EXPORT(sqInt)
primitiveDepth(void)
{
	DepthState st;
	sqInt bytes, tag, ret;
	int result;

	if (!argCount(3) || !opAt(2)) {
		return 0;
	}
	if (!rangeAt(0, 0, STACK_SIZE - 32 * 1024, &bytes) || !rangeAt(1, INT32_MIN, INT32_MAX, &tag)) {
		return fail(PrimErrBadArgument);
	}
	memset(&st, 0, sizeof st);
	st.bytes = bytes;
	st.chunk = 4096;
	st.tag = (int32_t)tag;
	if (runOver(cbk_run(&depthKind, 0, 0, depthBody, &st, &result), &ret)) {
		return ret;
	}
	return (sqInt)depthFinish(0, result);
}

static int64_t
depthFinish(int64_t opIndex, int result)
{
	DepthState st = *(DepthState *)cbk_state(cbk_finished());
	sqInt triple, answer;

	(void)opIndex;
	cbk_release();
	if (result != CBK_OK) {
		return fail(PrimErrInappropriate);
	}
	triple = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), 3);
	if (!triple || interpreterProxy->failed() || !(answer = integerOf(st.answer))) {
		return interpreterProxy->failed() ? 0 : fail(PrimErrNoMemory);
	}
	/* (the answer is an int64 of the image's block: agy u6 A16) */
	interpreterProxy->storePointerofObjectwithValue(0, triple, answer);
	interpreterProxy->storePointerofObjectwithValue(1, triple, interpreterProxy->integerObjectOf((sqInt)st.used));
	interpreterProxy->storePointerofObjectwithValue(2, triple, interpreterProxy->integerObjectOf(STACK_SIZE));
	return interpreterProxy->methodReturnValue(triple);
}

/*	primSink: n into: values tag: tag every: k bigBytes: b op: op */
EXPORT(sqInt)
primitiveSink(void)
{
	SinkState st;
	sqInt n, tag, every, big, ret;
	int result;

	if (!argCount(6) || !opAt(5)) {
		return 0;
	}
	if (!rangeAt(0, 0, 1 << 24, &n) || !isArray(arg(1)) || interpreterProxy->slotSizeOf(arg(1)) < n
	    || !rangeAt(2, INT32_MIN, INT32_MAX, &tag) || !rangeAt(3, 0, 1 << 24, &every)
	    || !rangeAt(4, 0, 1 << 28, &big)) {
		return fail(PrimErrBadArgument);
	}
	if (interpreterProxy->isOopImmutable(arg(1))) {
		return fail(PrimErrNoModification);
	}
	memset(&st, 0, sizeof st);
	st.n = n;
	st.tag = (int32_t)tag;
	st.every = every;
	st.big = big;
	if (runOver(cbk_run(&sinkKind, 0, 0, sinkBody, &st, &result), &ret)) {
		return ret;
	}
	return (sqInt)sinkFinish(0, result);
}

static int64_t
sinkFinish(int64_t opIndex, int result)
{
	SinkState st = *(SinkState *)cbk_state(cbk_finished());

	(void)opIndex;
	cbk_release();
	if (result != CBK_OK) {
		return fail(PrimErrInappropriate);
	}
	return answerInteger(st.written);
}

/*	primWrongThread: tag op: op */
EXPORT(sqInt)
primitiveWrongThread(void)
{
	WrongThreadState st;
	sqInt tag, ret;
	int result;

	if (!argCount(2) || !opAt(1)) {
		return 0;
	}
	if (!rangeAt(0, INT32_MIN, INT32_MAX, &tag)) {
		return fail(PrimErrBadArgument);
	}
	memset(&st, 0, sizeof st);
	st.tag = (int32_t)tag;
	if (runOver(cbk_run(&wrongThreadKind, 0, 0, wrongThreadBody, &st, &result), &ret)) {
		return ret;
	}
	return (sqInt)wrongThreadFinish(0, result);
}

static int64_t
wrongThreadFinish(int64_t opIndex, int result)
{
	WrongThreadState st = *(WrongThreadState *)cbk_state(cbk_finished());
	sqInt pair, answer;

	(void)opIndex;
	cbk_release();
	if (result != CBK_OK) {
		return fail(PrimErrInappropriate);
	}
	pair = interpreterProxy->instantiateClassindexableSize(interpreterProxy->classArray(), 2);
	if (!pair || interpreterProxy->failed() || !(answer = integerOf(st.answer))) {
		return interpreterProxy->failed() ? 0 : fail(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(0, pair, interpreterProxy->integerObjectOf(st.threadStatus));
	interpreterProxy->storePointerofObjectwithValue(1, pair, answer);
	return interpreterProxy->methodReturnValue(pair);
}

/*	primProbeOpen: calls
	A probe statement whose every execution calls back calls times
	(0 .. 2^40; plus 2^41: a timed statement); answers its id */
EXPORT(sqInt)
primitiveProbeOpen(void)
{
	sqInt calls;
	int k;

	if (!argCount(1)) {
		return 0;
	}
	if (!rangeAt(0, 0, 2 * MAX_CALLS + MAX_CALLS, &calls) || (calls >= MAX_CALLS + 1 && calls < 2 * MAX_CALLS)) {
		return fail(PrimErrBadArgument);
	}
	for (k = 0; k < MAX_STATEMENTS; k++) {
		if (!statementLive[k]) {
			statementGens[k]++;
			statementLive[k] = 1;
			statementTimed[k] = calls >= 2 * MAX_CALLS;
			statementCalls[k] = calls >= 2 * MAX_CALLS ? calls - 2 * MAX_CALLS : calls;
			return answerInteger(statementId(k));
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
	if (cbk_handle_busy((uint64_t)statementId(k))) {
		return fail(PrimErrInappropriate);
	}
	statementLive[k] = 0;
	return answerInteger(0);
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
	if (!interpreterProxy->isWords(oop)) {
		return 0;
	}
	u->units = (size_t)interpreterProxy->byteSizeOf(oop) / 4;
	u->base = interpreterProxy->firstIndexableField(oop);
	return (u->units == 0 || u->base != NULL) && interpreterProxy->isMemberOf(oop, (char *)"WordArray");
}

/* An empty words object whose class is not Float nor String, as SQLite's
   wideProtoAt */
static int
wideProtoAt(int i, sqInt *cls)
{
	sqInt oop = arg(i);

	if (!interpreterProxy->isWords(oop) || interpreterProxy->byteSizeOf(oop) != 0) {
		return 0;
	}
	*cls = interpreterProxy->fetchClassOf(oop);
	return *cls != interpreterProxy->classFloat() && *cls != interpreterProxy->classString();
}

/*	primProbeStep: stmt into: values max: maxRows limits: limitsWords
		header: headerWords wide: wideProto op: anOpOrNil
	SQLite step's arguments and checks (SQLitePlugin.c primitiveStep), and
	the op of DC-7.  Answers 101, -3 (aborted), -4 (a wrong answer), or the
	op while a request is pending. */
EXPORT(sqInt)
primitiveProbeStep(void)
{
	sqInt values, wideClass, maxRows, ret;
	Units limits, header;
	uint32_t lim[8], out[10];
	size_t slots;
	int stmt, result;
	ProbeState st;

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
	if (arg(6) == interpreterProxy->nilObject()) {
		/* today's path: no kit */
		memcpy(header.base, out, sizeof out);
		return answerInteger(STEP_DONE);
	}
	if (arg(6) == values || arg(6) == header.oop || arg(6) == limits.oop || arg(6) == arg(5)) {
		return fail(PrimErrBadArgument);
	}
	memset(&st, 0, sizeof st);
	st.statement = stmt;
	st.timed = statementTimed[stmt];
	st.calls = statementCalls[stmt];
	if (runOver(cbk_run(&probeKind, 0, (uint64_t)statementId(stmt), probeBody, &st, &result), &ret)) {
		return ret;
	}
	return (sqInt)probeFinish(0, result);
}

static int64_t
probeFinish(int64_t opIndex, int result)
{
	ProbeState *f;
	uint32_t out[10];
	sqInt h;

	(void)opIndex;
	memset(out, 0, sizeof out);
	/* the end: the header is the one of op.buffers (R-K1) */
	f = cbk_state(cbk_finished());
	out[0] = (uint32_t)(f->made > UINT32_MAX ? UINT32_MAX : f->made);
	h = cbk_destination(cbk_finished(), 1);
	if (interpreterProxy->isWords(h) && interpreterProxy->byteSizeOf(h) >= (sqInt)sizeof out) {
		memcpy(interpreterProxy->firstIndexableField(h), out, sizeof out);
	}
	cbk_release();
	return answerInteger(result);
}


#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "CallbackKitTestPlugin";
void* CallbackKitTestPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveCallArgs\000\002", (void*)primitiveCallArgs},
	{(void*)_m, "primitiveCallbackClose\000\000", (void*)primitiveCallbackClose},
	{(void*)_m, "primitiveCallbackInfo\000\000", (void*)primitiveCallbackInfo},
	{(void*)_m, "primitiveCallbackResume\000\002", (void*)primitiveCallbackResume},
	{(void*)_m, "primitiveCallN\000\002", (void*)primitiveCallN},
	{(void*)_m, "primitiveDepth\000\002", (void*)primitiveDepth},
	{(void*)_m, "primitiveNest\000\002", (void*)primitiveNest},
	{(void*)_m, "primitiveProbeClose\000\000", (void*)primitiveProbeClose},
	{(void*)_m, "primitiveProbeOpen\000\000", (void*)primitiveProbeOpen},
	{(void*)_m, "primitiveProbeStep\000\002", (void*)primitiveProbeStep},
	{(void*)_m, "primitiveSink\000\002", (void*)primitiveSink},
	{(void*)_m, "primitiveWrongThread\000\002", (void*)primitiveWrongThread},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule\000\377", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* ifdef SQ_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveCallArgsAccessorDepth = 2;
EXPORT(signed char) primitiveCallbackCloseAccessorDepth = 0;
EXPORT(signed char) primitiveCallbackInfoAccessorDepth = 0;
EXPORT(signed char) primitiveCallbackResumeAccessorDepth = 2;
EXPORT(signed char) primitiveCallNAccessorDepth = 2;
EXPORT(signed char) primitiveDepthAccessorDepth = 2;
EXPORT(signed char) primitiveNestAccessorDepth = 2;
EXPORT(signed char) primitiveProbeCloseAccessorDepth = 0;
EXPORT(signed char) primitiveProbeOpenAccessorDepth = 0;
EXPORT(signed char) primitiveProbeStepAccessorDepth = 2;
EXPORT(signed char) primitiveSinkAccessorDepth = 2;
EXPORT(signed char) primitiveWrongThreadAccessorDepth = 2;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
