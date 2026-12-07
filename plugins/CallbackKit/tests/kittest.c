/* kittest.c -- the callback kit's C tests (tests/run-c-tests.sh).
 *
 * Part 1, the core (always): the op table, the packed ids (SPEC 5.3) and
 * their FIFO of free slots, CBK_TOO_DEEP at CBK_MAX_OPS live operations,
 * the request numbering (DC-34), answers of every kind copied into the
 * answer buffer, abort propagation (CBK_ABORT, CBK_BAD_ANSWER, then
 * CBK_ABORT at once), close of a pending operation, the clock of
 * cbk_image_us, CBK_WRONG_THREAD from another thread (the operation
 * untouched), a stale id after a simulated reload, 64 operations answered in
 * a random order (no LIFO), a 4 MiB stack recursed to 3.5 MiB (its
 * high-water mark), the stack cache, the request hook's failure, unload
 * refused while an operation is live, and the backend "none".  Without a
 * stack switch (CBK_CORO_SUPPORTED 0, or PHARO_CBK_BACKEND=none) only the
 * refusals are checked.
 *
 * Part 2, the glue (with -DCBK_TEST_GLUE): the CallbackKitTestPlugin's
 * primitives over the fake VM of fakevm.c, sent as
 * CallbackKitOperation>>run: sends them (the op answered while a request
 * waits): every cbk_kind both ways (NaN, +-0.0, the int64 limits, invalid
 * UTF-8, empty values, UCS-4 above 0x10FFFF), bad answers refused with
 * PrimErrCallbackError and the op left pending, a mismatched answer
 * number, stale and closed ids, close idempotent, PrimErrLimitExceeded,
 * an op of another kind, the sink writing into a destination of
 * op.buffers, a forwarder in op.buffers, an allocation failure in a
 * request, nested operations, the depth and wrong-thread primitives, the
 * probe statement busy while its op lives, primCallbackInfo, unload; and,
 * through the fake VM's check of every proxy call, that nothing on a kit
 * stack calls a function R-K2 forbids (a planted forbidden call proves the
 * check).
 *
 * Usage: kittest [--quick].  Exits 1 when a check failed. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if !defined(_WIN32)
# include <pthread.h>
# include <unistd.h>
#else
# include <windows.h>
#endif

#include "cbk.h"
#include "../src/core/cbkCore.h"

#ifdef CBK_TEST_GLUE
# include "sqConfig.h"
# include "virtualMachine.h"
# include "sqPlatformSpecific.h"
# include "cbkGlue.h"
# include "fakevm.h"
#endif

static int failures, checks;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } while (0)

static int quick;


/*** Part 1: the core ***/

typedef struct {
	int32_t tag;
	int64_t n;
	int64_t sum;
	int last;
	int after;		/* the status of a call made after a failed one */
	uint32_t accept;
	cbk_value got;		/* the last answer */
	unsigned char copy[64];
	size_t copied;
} CallState;

static const cbk_kind_config smallKind = { "core small", 64 * 1024, sizeof(CallState), 0, 0, NULL, NULL };
static const cbk_kind_config timedKind = { "core timed", 64 * 1024, sizeof(CallState), 0, 1, NULL, NULL };
static const cbk_kind_config otherKind = { "core other", 128 * 1024, sizeof(CallState), 0, 0, NULL, NULL };

static int
returnSeven(cbk_op *op, void *s)
{
	(void)op;
	(void)s;
	return 7;
}

/* n calls of {i}, summing the answers; after a failure, one more call */
static int
callBody(cbk_op *op, void *s)
{
	CallState *st = s;
	cbk_value arg;
	int64_t i;

	arg.kind = CBK_INT;
	for (i = 1; i <= st->n; i++) {
		arg.u.i = i;
		st->last = cbk_call(op, st->tag, &arg, 1, st->accept ? st->accept : CBK_ACCEPT(CBK_INT), &st->got);
		if (st->last != CBK_OK) {
			st->after = cbk_call(op, st->tag, &arg, 1, CBK_ACCEPT(CBK_INT), &st->got);
			return st->last;
		}
		if (st->got.kind == CBK_INT) {
			st->sum += st->got.u.i;
		} else if (st->got.kind >= CBK_UTF8) {
			size_t bytes = st->got.u.s.n * (st->got.kind == CBK_UCS4 ? 4 : st->got.kind == CBK_INTS ? 8 : 1);

			st->copied = bytes < sizeof st->copy ? bytes : sizeof st->copy;
			memcpy(st->copy, st->got.u.s.p, st->copied);
		}
	}
	return CBK_OK;
}

/* Answers the pending request of op with the integer v and resumes it */
static int
answerInt(cbk_op *op, int64_t v)
{
	cbk_value a;

	a.kind = CBK_INT;
	a.u.i = v;
	cbk_core_answer(op, CBK_OK, &a);
	return cbk_core_resume(op);
}

static int64_t
requestedInt(cbk_op *op)
{
	const cbk_value *args;
	int nargs;

	cbk_core_request(op, &args, &nargs, NULL);
	return nargs == 1 && args[0].kind == CBK_INT ? args[0].u.i : -999;
}

static cbk_op *
openCall(const cbk_kind_config *k, int64_t n, uint64_t handle)
{
	CallState st;
	int status;
	cbk_op *op;

	memset(&st, 0, sizeof st);
	st.n = n;
	st.tag = 9;
	op = cbk_core_open(k, handle, callBody, &st, &status);
	CHECK(op != NULL && status == CBK_OK, "open: status %d", status);
	return op;
}

static void
testUnavailable(void)
{
	int status = -1;
	cbk_op *op = cbk_core_open(&smallKind, 0, returnSeven, NULL, &status);

	CHECK(op == NULL && status == CBK_UNAVAILABLE, "no backend: open answers CBK_UNAVAILABLE (%d)", status);
	CHECK(strcmp(cbk_core_backend_name(), "none") == 0, "no backend: named none (%s)", cbk_core_backend_name());
	CHECK(cbk_core_live() == 0, "no backend: nothing live");
}

static void
testIdsAndTable(void)
{
	int status, k, slotsSeen[CBK_MAX_OPS], distinct = 0;
	cbk_op *op, *ops[CBK_MAX_OPS + 1];
	int64_t id, first, ids[CBK_MAX_OPS * 2];
	uint64_t u;

	/* an id: tag, nonce, generation, slot; lookup; stale after free */
	op = cbk_core_open(&smallKind, 0, returnSeven, NULL, &status);
	CHECK(op != NULL, "open");
	id = cbk_core_id(op);
	u = (uint64_t)id;
	CHECK((u >> 56) == 1 && ((u >> 20) & 0xFFFFF) >= 1 && (u & 0xFFFFF) < CBK_MAX_OPS && id < ((int64_t)1 << 60),
	      "packed id %#llx", (unsigned long long)u);
	CHECK(cbk_core_lookup(id) == op, "lookup of a live id");
	CHECK(cbk_core_lookup(id ^ 1) == NULL && cbk_core_lookup(0) == NULL && cbk_core_lookup(-id) == NULL,
	      "lookup of other ids");
	CHECK(cbk_core_resume(op) == CBK_CORE_DONE && cbk_core_result(op) == 7, "a body without callbacks");
	cbk_core_free(op);
	CHECK(cbk_core_lookup(id) == NULL, "a freed id is stale");
	CHECK(cbk_core_live() == 0, "nothing live");

	/* the FIFO: 2 * CBK_MAX_OPS opens and frees, one at a time, visit
	   every slot before reusing one */
	memset(slotsSeen, 0, sizeof slotsSeen);
	first = 0;
	for (k = 0; k < CBK_MAX_OPS * 2; k++) {
		op = cbk_core_open(&smallKind, 0, returnSeven, NULL, &status);
		ids[k] = cbk_core_id(op);
		if (k < CBK_MAX_OPS && !slotsSeen[ids[k] & 0xFFFFF]++) {
			distinct++;
		}
		if (k == 0) {
			first = ids[k];
		}
		cbk_core_resume(op);
		cbk_core_free(op);
	}
	CHECK(distinct == CBK_MAX_OPS, "FIFO: %d distinct slots in %d opens", distinct, CBK_MAX_OPS);
	CHECK((ids[CBK_MAX_OPS] & 0xFFFFF) == (first & 0xFFFFF) && ids[CBK_MAX_OPS] != first,
	      "the 65th open reuses the first slot with another generation");
	for (k = 0; k < CBK_MAX_OPS * 2; k++) {
		CHECK(cbk_core_lookup(ids[k]) == NULL, "every id of a freed op is stale");
	}

	/* 64 live, then CBK_TOO_DEEP */
	for (k = 0; k < CBK_MAX_OPS; k++) {
		ops[k] = cbk_core_open(&smallKind, (uint64_t)k, returnSeven, NULL, &status);
		CHECK(ops[k] != NULL, "live op %d", k);
	}
	op = cbk_core_open(&smallKind, 0, returnSeven, NULL, &status);
	CHECK(op == NULL && status == CBK_TOO_DEEP, "65th live op: CBK_TOO_DEEP (%d)", status);
	CHECK(cbk_core_live() == CBK_MAX_OPS, "64 live");
	CHECK(cbk_core_handle_busy(5) && !cbk_core_handle_busy(1000), "handles busy");
	CHECK(cbk_core_shutdown() == 0, "unload refused while ops are live");
	for (k = 0; k < CBK_MAX_OPS; k++) {
		CHECK(cbk_core_close(ops[k]) == 0, "close of a fresh op answers 0");
	}
	CHECK(cbk_core_live() == 0 && !cbk_core_handle_busy(5), "all closed");
}

static void
testRequests(void)
{
	cbk_op *op, *other;
	uint64_t s1, s2, s3;
	int64_t id;
	CallState *st;

	/* numbering: three requests, numbers count up across ops */
	op = openCall(&smallKind, 3, 1);
	CHECK(cbk_core_resume(op) == CBK_CORE_PENDING && cbk_core_pending(op), "first request");
	s1 = cbk_core_seq(op);
	CHECK(requestedInt(op) == 1 && cbk_core_request(op, NULL, NULL, NULL) == 9, "request {1} tag 9");
	CHECK(answerInt(op, 10) == CBK_CORE_PENDING && requestedInt(op) == 2, "second request");
	s2 = cbk_core_seq(op);
	other = openCall(&otherKind, 1, 2);
	CHECK(cbk_core_resume(other) == CBK_CORE_PENDING, "another op's request");
	s3 = cbk_core_seq(other);
	CHECK(s1 > 0 && s2 == s1 + 1 && s3 == s2 + 1, "numbers %llu %llu %llu", (unsigned long long)s1,
	      (unsigned long long)s2, (unsigned long long)s3);
	CHECK(cbk_epoch(op) == 1, "epoch 1 after one answer");
	CHECK(answerInt(op, 20) == CBK_CORE_PENDING && answerInt(op, 30) == CBK_CORE_DONE, "third answer ends it");
	st = cbk_state(op);
	CHECK(cbk_core_result(op) == CBK_OK && st->sum == 60 && cbk_epoch(op) == 3, "sum %lld", (long long)st->sum);
	cbk_core_free(op);
	CHECK(answerInt(other, 5) == CBK_CORE_DONE, "the other op, answered after");
	cbk_core_free(other);

	/* an abort answer: the body sees CBK_ABORT, and its next call too, at once */
	op = openCall(&smallKind, 5, 0);
	cbk_core_resume(op);
	answerInt(op, 1);
	cbk_core_answer(op, CBK_ABORT, NULL);
	CHECK(cbk_core_resume(op) == CBK_CORE_DONE, "aborted op ends");
	st = cbk_state(op);
	CHECK(st->last == CBK_ABORT && st->after == CBK_ABORT && cbk_aborting(op), "abort, then abort at once (%d %d)",
	      st->last, st->after);
	cbk_core_free(op);

	/* a bad answer: CBK_BAD_ANSWER, then CBK_ABORT */
	op = openCall(&smallKind, 5, 0);
	cbk_core_resume(op);
	cbk_core_answer(op, CBK_BAD_ANSWER, NULL);
	cbk_core_resume(op);
	st = cbk_state(op);
	CHECK(st->last == CBK_BAD_ANSWER && st->after == CBK_ABORT, "bad answer, then abort (%d %d)", st->last, st->after);
	cbk_core_free(op);

	/* resumed without an answer: abort (the default answer) */
	op = openCall(&smallKind, 2, 0);
	cbk_core_resume(op);
	cbk_core_resume(op);
	st = cbk_state(op);
	CHECK(cbk_core_finished(op) && st->last == CBK_ABORT, "a resume without an answer aborts");
	cbk_core_free(op);

	/* close of a pending op */
	op = openCall(&smallKind, 1000000, 3);
	cbk_core_resume(op);
	answerInt(op, 1);
	id = cbk_core_id(op);
	CHECK(cbk_core_close(op) == CBK_ABORT, "close answers the body's result (abort)");
	CHECK(cbk_core_lookup(id) == NULL && cbk_core_live() == 0, "closed: stale, nothing live");
}

/* LIFO groups (cbk_set_lifo_group): an op of a group cannot be closed
   while one of the same group opened after it is live; other groups and
   ops without a group close in any order */
static void
testLifoGroups(void)
{
	cbk_op *outer, *inner, *otherGroup, *plain;

	outer = openCall(&smallKind, 3, 1);
	cbk_set_lifo_group(outer, 77);
	CHECK(cbk_core_resume(outer) == CBK_CORE_PENDING, "outer pending");
	/* nested in outer's callback: the same group, another group, no group */
	inner = openCall(&smallKind, 3, 2);
	cbk_set_lifo_group(inner, 77);
	otherGroup = openCall(&smallKind, 3, 3);
	cbk_set_lifo_group(otherGroup, 78);
	plain = openCall(&smallKind, 3, 4);
	cbk_core_resume(inner);
	cbk_core_resume(otherGroup);
	cbk_core_resume(plain);
	CHECK(cbk_core_lifo_blocked(outer), "outer refused while an inner op of its group is live");
	CHECK(!cbk_core_lifo_blocked(inner) && !cbk_core_lifo_blocked(otherGroup) && !cbk_core_lifo_blocked(plain),
	      "the innermost of a group, another group and no group close");
	CHECK(answerInt(inner, 1) == CBK_CORE_PENDING, "the refusal changed nothing: inner runs on");
	CHECK(cbk_core_close(inner) == CBK_ABORT, "inner closed first");
	CHECK(!cbk_core_lifo_blocked(outer), "then outer may close");
	CHECK(cbk_core_close(outer) == CBK_ABORT && cbk_core_close(otherGroup) == CBK_ABORT && cbk_core_close(plain) == CBK_ABORT,
	      "all closed");
	/* a group's op opened before outer does not hold it */
	inner = openCall(&smallKind, 1, 5);
	cbk_set_lifo_group(inner, 79);
	outer = openCall(&smallKind, 1, 6);
	cbk_set_lifo_group(outer, 79);
	CHECK(cbk_core_lifo_blocked(inner) && !cbk_core_lifo_blocked(outer), "the order of the opens counts");
	cbk_core_close(outer);
	cbk_core_close(inner);
	CHECK(cbk_core_live() == 0, "nothing live");
}

static void
testAnswerKinds(void)
{
	static const char text[] = "h\xC3\xA9llo";
	static const uint32_t units[] = { 0x41, 0x10FFFF, 0x110000 };
	static const int64_t ints[] = { INT64_MIN, INT64_MAX };
	cbk_value a;
	cbk_op *op;
	CallState st, *s;
	int status;
	char local[16];

	memset(&st, 0, sizeof st);
	st.n = 4;
	st.accept = CBK_ACCEPT_ANY;
	op = cbk_core_open(&smallKind, 0, callBody, &st, &status);
	cbk_core_resume(op);
	/* UTF-8 from a buffer of the caller, which is then overwritten: the
	   answer was copied */
	memcpy(local, text, sizeof text);
	a.kind = CBK_UTF8;
	a.u.s.p = local;
	a.u.s.n = sizeof text - 1;
	CHECK(cbk_core_answer(op, CBK_OK, &a) == 0, "answer copied");
	memset(local, 'x', sizeof local);
	cbk_core_resume(op);
	s = cbk_state(op);
	CHECK(s->copied == sizeof text - 1 && memcmp(s->copy, text, s->copied) == 0, "UTF-8 answer bytes");
	a.kind = CBK_UCS4;
	a.u.s.p = units;
	a.u.s.n = 3;
	cbk_core_answer(op, CBK_OK, &a);
	cbk_core_resume(op);
	CHECK(s->copied == 12 && memcmp(s->copy, units, 12) == 0, "UCS-4 answer units");
	a.kind = CBK_INTS;
	a.u.s.p = ints;
	a.u.s.n = 2;
	cbk_core_answer(op, CBK_OK, &a);
	cbk_core_resume(op);
	CHECK(s->copied == 16 && memcmp(s->copy, ints, 16) == 0, "INTS answer");
	a.kind = CBK_BYTES;
	a.u.s.p = "";
	a.u.s.n = 0;
	cbk_core_answer(op, CBK_OK, &a);
	CHECK(cbk_core_resume(op) == CBK_CORE_DONE && s->got.kind == CBK_BYTES && s->got.u.s.n == 0
	      && s->got.u.s.p != NULL, "empty BYTES answer");
	cbk_core_free(op);
}

static void
testClock(void)
{
	cbk_op *op = openCall(&timedKind, 2, 0), *untimed;
	int64_t t0 = cbk_core_now_us();

	cbk_core_resume(op);
#if defined(_WIN32)
	Sleep(30);
#else
	usleep(30000);
#endif
	answerInt(op, 1);
	answerInt(op, 1);
	CHECK(cbk_image_us(op) >= 29000 && cbk_image_us(op) <= cbk_core_now_us() - t0,
	      "image time %lld us for a 30 ms answer", (long long)cbk_image_us(op));
	cbk_core_free(op);
	untimed = openCall(&smallKind, 1, 0);
	cbk_core_resume(untimed);
	answerInt(untimed, 1);
	CHECK(cbk_image_us(untimed) == 0, "an untimed kind keeps no image time");
	cbk_core_free(untimed);
}

#if CBK_CORO_SUPPORTED && !defined(_WIN32)
typedef struct {
	cbk_op *op;
	int status;
} ThreadCall;

static void *
otherThreadCall(void *p)
{
	ThreadCall *t = p;
	cbk_value arg, answer;

	arg.kind = CBK_INT;
	arg.u.i = 77;
	t->status = cbk_call(t->op, 1, &arg, 1, CBK_ACCEPT(CBK_INT), &answer);
	return NULL;
}

typedef struct {
	int threadStatus;
	uint64_t seqBefore, seqAfter;
	int abortingAfter;
	int finalStatus;
	int onStack;
} ThreadState;

static const cbk_kind_config threadKind = { "core thread", 64 * 1024, sizeof(ThreadState), 0, 0, NULL, NULL };

static int
threadBody(cbk_op *op, void *s)
{
	ThreadState *st = s;
	ThreadCall t;
	pthread_t thread;
	cbk_value arg, answer;

	st->onStack = cbk_core_on_kit_stack();
	t.op = op;
	t.status = -1;
	st->seqBefore = cbk_core_seq(op);
	if (pthread_create(&thread, NULL, otherThreadCall, &t) == 0) {
		pthread_join(thread, NULL);
	}
	st->threadStatus = t.status;
	st->seqAfter = cbk_core_seq(op);
	st->abortingAfter = cbk_aborting(op);
	arg.kind = CBK_INT;
	arg.u.i = 1;
	st->finalStatus = cbk_call(op, 1, &arg, 1, CBK_ACCEPT(CBK_INT), &answer);
	return st->finalStatus;
}

static void
testWrongThread(void)
{
	int status;
	cbk_op *op = cbk_core_open(&threadKind, 0, threadBody, NULL, &status);
	ThreadState *st;

	CHECK(!cbk_core_on_kit_stack(), "the test runs on its own stack");
	CHECK(cbk_core_resume(op) == CBK_CORE_PENDING, "the body's own call is pending");
	st = cbk_state(op);
	CHECK(st->threadStatus == CBK_WRONG_THREAD, "another thread: CBK_WRONG_THREAD (%d)", st->threadStatus);
	CHECK(st->seqBefore == st->seqAfter && !st->abortingAfter, "the op untouched");
	CHECK(st->onStack, "the body runs on the kit stack");
	CHECK(answerInt(op, 1) == CBK_CORE_DONE && st->finalStatus == CBK_OK, "the body's own call answered");
	cbk_core_free(op);
}
#endif

typedef struct {
	int64_t target;
	int64_t chunk;
	int status;
} DeepState;

static const cbk_kind_config deepKind = { "core deep", 4 * 1024 * 1024, sizeof(DeepState), 0, 0, NULL, NULL };

static int
deepen(cbk_op *op, DeepState *st, int64_t remaining)
{
	/* a frame of st->chunk bytes: a size the compiler cannot know, so it
	   cannot shrink the frame; its lowest and highest bytes written,
	   non-zero (the high-water mark sees them) */
	volatile unsigned char *frame = __builtin_alloca((size_t)st->chunk);
	cbk_value arg, answer;
	int rc;

	frame[0] = (unsigned char)(remaining | 1);
	frame[st->chunk - 1] = frame[0];
	if (remaining > st->chunk) {
		rc = deepen(op, st, remaining - st->chunk);
		return rc + (frame[0] != frame[st->chunk - 1]);
	}
	arg.kind = CBK_INT;
	arg.u.i = st->target;
	return cbk_call(op, 1, &arg, 1, CBK_ACCEPT(CBK_INT), &answer);
}

static int
deepBody(cbk_op *op, void *s)
{
	DeepState *st = s;

	st->status = deepen(op, st, st->target);
	return st->status;
}

static void
testDeepStack(void)
{
	DeepState d;
	cbk_op *op;
	int status;
	size_t used;

	memset(&d, 0, sizeof d);
	d.target = 3584 * 1024;
	d.chunk = 8192;	/* 3.5 MiB of a 4 MiB stack (SQLite's kind) */
	op = cbk_core_open(&deepKind, 0, deepBody, &d, &status);
	CHECK(op != NULL, "a 4 MiB op");
	CHECK(cbk_core_resume(op) == CBK_CORE_PENDING, "called back at 3.5 MiB");
	used = cbk_core_stack_used(op);
#if defined(_WIN32)
	CHECK(used == 0, "fibers: not seen");
#else
	CHECK(used >= 3584 * 1024 && used <= 4 * 1024 * 1024, "high-water %zu bytes of 4 MiB", used);
	CHECK(cbk_core_stack_high_water() >= used, "the copy's high-water");
#endif
	CHECK(answerInt(op, 1) == CBK_CORE_DONE, "back up");
	cbk_core_free(op);
}

/* A kind whose stack size is no multiple of the page: its stack, made
   page-rounded, goes back to the cache and is taken again by the next op of
   the kind (agy u6 A16: takeStack compared the cached, rounded size with the
   kind's own; on 16 KiB pages the stack was never reused, and one more was
   made at each op until the cache was full).  The reuse is seen by the
   high-water mark the first op left on the stack.  Red only where pages are
   larger than the gap the cache accepts (4 KiB): CI's 16 KiB pages */
static const cbk_kind_config oddKind = { "core odd", 64 * 1024 + 100, sizeof(DeepState), 0, 0, NULL, NULL };

static void
testOddStackSizeIsReused(void)
{
	DeepState d;
	cbk_op *op;
	int status, k;
	size_t used, reused;

	for (k = 0; k < 2; k++) {
		memset(&d, 0, sizeof d);
		d.target = 40 * 1024 + 8192 * k;
		d.chunk = 4096;
		op = cbk_core_open(&oddKind, 0, deepBody, &d, &status);
		CHECK(op != NULL, "an op of a stack of 64 KiB + 100");
		if (op == NULL) {
			return;
		}
		reused = cbk_core_stack_used(op);
		CHECK(cbk_core_resume(op) == CBK_CORE_PENDING, "called back at %ld bytes", (long)d.target);
		used = cbk_core_stack_used(op);
#if !defined(_WIN32)
		CHECK(used >= (size_t)d.target, "high-water %zu", used);
		if (k == 1) {
			CHECK(reused >= 40 * 1024, "the second op took the first op's stack from the cache (high-water %zu before it ran)",
			      reused);
		}
#else
		(void)used;
		(void)reused;
#endif
		CHECK(answerInt(op, 1) == CBK_CORE_DONE, "back up");
		cbk_core_free(op);
	}
}

/* 64 operations live, answered in a random order: the coroutine has no
   order between operations */
static void
testInterleaved(void)
{
	cbk_op *ops[CBK_MAX_OPS];
	int64_t expected[CBK_MAX_OPS];
	int done = 0, k, rounds = 0;
	unsigned seed = 12345;

	for (k = 0; k < CBK_MAX_OPS; k++) {
		ops[k] = openCall(k % 2 ? &smallKind : &otherKind, 1 + k % 7, (uint64_t)k);
		expected[k] = 0;
		CHECK(cbk_core_resume(ops[k]) == CBK_CORE_PENDING, "op %d pending", k);
	}
	while (done < CBK_MAX_OPS && rounds < 100000) {
		rounds++;
		seed = seed * 1103515245u + 12345u;
		k = (int)((seed >> 16) % CBK_MAX_OPS);
		if (ops[k] == NULL) {
			continue;
		}
		expected[k] += requestedInt(ops[k]) * 3;
		if (answerInt(ops[k], requestedInt(ops[k]) * 3) == CBK_CORE_DONE) {
			CallState *st = cbk_state(ops[k]);

			CHECK(st->sum == expected[k] && cbk_core_result(ops[k]) == CBK_OK, "op %d sum", k);
			cbk_core_free(ops[k]);
			ops[k] = NULL;
			done++;
		}
	}
	CHECK(done == CBK_MAX_OPS && cbk_core_live() == 0, "all 64 done in a random order");
}

static int hookCalls, hookFails, retryLater;

static int
failingHook(cbk_op *op)
{
	(void)op;
	hookCalls++;
	return hookFails ? 9 /* PrimErrNoMemory */ : retryLater ? -9 : 0;
}

static void
testHookAndReload(void)
{
	cbk_op *op;
	CallState *st;
	int64_t id;

	/* the hook runs on the kit stack before each switch; its failure aborts */
	cbk_core_set_request_hook(failingHook);
	hookCalls = hookFails = 0;
	op = openCall(&smallKind, 3, 0);
	cbk_core_resume(op);
	answerInt(op, 1);
	hookFails = 1;
	CHECK(answerInt(op, 1) == CBK_CORE_DONE, "a failing hook ends the op");
	st = cbk_state(op);
	CHECK(hookCalls == 3 && st->last == CBK_ABORT && cbk_core_fail_code(op) == 9, "abort with the hook's code");
	cbk_core_free(op);
	/* a negative code: the request is undelivered, the op pending */
	hookFails = 0;
	op = openCall(&smallKind, 2, 0);
	cbk_core_resume(op);
	CHECK(cbk_core_undelivered(op) == 0, "delivered");
	retryLater = 1;
	CHECK(answerInt(op, 1) == CBK_CORE_PENDING && cbk_core_undelivered(op) == 9 && !cbk_aborting(op),
	      "a retryable hook failure: pending, undelivered");
	cbk_core_delivered(op);
	retryLater = 0;
	CHECK(answerInt(op, 1) == CBK_CORE_DONE && cbk_core_result(op) == CBK_OK, "then answered as usual");
	cbk_core_free(op);
	cbk_core_set_request_hook(NULL);

	/* a simulated reload: a new setup (a new nonce) makes every id stale */
	op = openCall(&smallKind, 2, 0);
	cbk_core_resume(op);
	id = cbk_core_id(op);
	cbk_core_setup((uint64_t)time(NULL) ^ 0xABCDEFull, NULL);
	CHECK(cbk_core_lookup(id) == NULL, "an id of an earlier setup is stale");
	CHECK(cbk_core_close(op) == CBK_ABORT, "closed by its handle");
	CHECK(cbk_core_shutdown() == 1, "unload allowed once nothing is live");
	op = openCall(&smallKind, 1, 0);	/* stacks are made again after the unload */
	cbk_core_resume(op);
	CHECK(answerInt(op, 1) == CBK_CORE_DONE, "an op after the unload");
	cbk_core_free(op);
}

static void
coreTests(void)
{
	cbk_core_set_request_hook(NULL);
	printf("-- core: backend %s, switch %s\n", cbk_core_backend_name(), cbk_core_switch_name());
	if (cbk_core_backend() != CBK_BACKEND_COROUTINE) {
		testUnavailable();
		return;
	}
	testIdsAndTable();
	testRequests();
	testLifoGroups();
	testAnswerKinds();
	testClock();
#if CBK_CORO_SUPPORTED && !defined(_WIN32)
	testWrongThread();
#endif
	testDeepStack();
	CHECK(cbk_core_shutdown() == 1, "the cached stacks freed");
	testOddStackSizeIsReused();
	testInterleaved();
	testHookAndReload();
	/* backend none by the override */
	cbk_core_setup(42, "none");
	testUnavailable();
	cbk_core_setup(43, "coroutine");
	CHECK(cbk_core_backend() == CBK_BACKEND_COROUTINE, "coroutine again");
}


/*** Part 2: the glue ***/

#ifdef CBK_TEST_GLUE

typedef sqInt (*Prim)(void);

#ifdef GLUE_BUILTIN
extern void *CallbackKitTestPlugin_exports[][3];

static void *
lookup(const char *name)
{
	int k;

	for (k = 0; CallbackKitTestPlugin_exports[k][1] != NULL; k++) {
		if (strcmp((const char *)CallbackKitTestPlugin_exports[k][1], name) == 0) {
			return CallbackKitTestPlugin_exports[k][2];
		}
	}
	printf("FAIL: no %s in the exports table\n", name);
	exit(1);
}
#else
sqInt setInterpreter(struct VirtualMachine *);
sqInt initialiseModule(void);
sqInt shutdownModule(void);
sqInt primitiveCallN(void);
sqInt primitiveCallArgs(void);
sqInt primitiveNest(void);
sqInt primitiveDepth(void);
sqInt primitiveSink(void);
sqInt primitiveWrongThread(void);
sqInt primitiveProbeOpen(void);
sqInt primitiveProbeClose(void);
sqInt primitiveProbeStep(void);
sqInt primitiveCallbackClose(void);
sqInt primitiveCallbackInfo(void);
sqInt primitiveCallbackResume(void);

static void *
lookup(const char *name)
{
	static const struct { const char *name; void *f; } table[] = {
		{ "setInterpreter", (void *)setInterpreter }, { "initialiseModule", (void *)initialiseModule },
		{ "shutdownModule", (void *)shutdownModule }, { "primitiveCallN", (void *)primitiveCallN },
		{ "primitiveCallArgs", (void *)primitiveCallArgs }, { "primitiveNest", (void *)primitiveNest },
		{ "primitiveDepth", (void *)primitiveDepth }, { "primitiveSink", (void *)primitiveSink },
		{ "primitiveWrongThread", (void *)primitiveWrongThread }, { "primitiveProbeOpen", (void *)primitiveProbeOpen },
		{ "primitiveProbeClose", (void *)primitiveProbeClose }, { "primitiveProbeStep", (void *)primitiveProbeStep },
		{ "primitiveCallbackClose", (void *)primitiveCallbackClose },
		{ "primitiveCallbackInfo", (void *)primitiveCallbackInfo },
		{ "primitiveCallbackResume", (void *)primitiveCallbackResume } };
	size_t k;

	for (k = 0; k < sizeof table / sizeof table[0]; k++) {
		if (strcmp(table[k].name, name) == 0) {
			return table[k].f;
		}
	}
	printf("FAIL: no %s\n", name);
	exit(1);
}
#endif

static Prim pCallN, pCallArgs, pNest, pDepth, pSink, pWrongThread, pProbeOpen, pProbeClose, pProbeStep, pClose, pInfo, pResume;
/* run: resumes a live op with the kit's resume primitive (as the image's
   CallbackKitOperation>>run: does), else with its own primitive again */
static int useResume;

enum { OP_ID = 0, OP_BUFFERS = 2, OP_TAG = 3, OP_ARGS = 4, OP_SEQ = 5, OP_ANSWER = 6, OP_ANSWER_SEQ = 7, OP_WIDE = 8 };

typedef sqInt (*Answerer)(sqInt op, sqInt tag, sqInt args, void *ctx);

/* CallbackKitOperation>>run: over the fake VM: sends prim until it answers
   anything but the op, answering each request with answerer (with the
   resume primitive when useResume and the op is live) */
static FakeAnswer
run(Prim prim, int nargs, const sqInt *args, sqInt op, Answerer answerer, void *ctx)
{
	FakeAnswer a;
	int rounds = 0;
	sqInt rargs[2];

	a = fake_call(prim, nargs, args);
	for (;;) {
		if (a.code != 0 || !a.returned || a.value != op) {
			return a;
		}
		if (++rounds > 10000000) {
			printf("FAIL: run: did not end\n");
			return a;
		}
		fake_set_slot(op, OP_ANSWER, answerer(op, fake_slot(op, OP_TAG), fake_slot(op, OP_ARGS), ctx));
		fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
		if (useResume && fake_int_value(fake_slot(op, OP_ID)) != 0) {
			rargs[0] = op;
			rargs[1] = fake_slot(op, OP_ANSWER);
			a = fake_call(pResume, 2, rargs);
		} else {
			a = fake_call(prim, nargs, args);
		}
	}
}

static int
isString(sqInt oop, sqInt cls, const char *bytes, size_t n)
{
	return fake_is_object(oop) && fake_class_of(oop) == cls && fake_size(oop) == n
	    && (n == 0 || memcmp(fake_body(oop), bytes, n) == 0);
}

static int
isWide(sqInt oop, const uint32_t *units, size_t n)
{
	return fake_is_object(oop) && fake_class_of(oop) == fakeWideString && fake_size(oop) == n
	    && (n == 0 || memcmp(fake_body(oop), units, n * 4) == 0);
}

static int
isInt(sqInt oop, int64_t v)
{
	int64_t w;

	return fake_int64(oop, &w) && w == v;
}

static int
sameBits(double a, double b)
{
	return memcmp(&a, &b, 8) == 0;
}

/* The request of callArgs case 0, checked object by object */
static sqInt
checkCase0(sqInt op, sqInt tag, sqInt args, void *ctx)
{
	static const uint32_t wide1[] = { 'h', 0xE9, 'l', 'l', 'o', ' ', 0x20AC, ' ', 0x1F600 };
	static const uint32_t invalid[] = { 'a', 0xFFFD, 0xFFFD, 'b', 0xFFFD, 0xFFFD, 0xFFFD, 0xFFFD, 0xFFFD, 0xFFFD,
		0xFFFD, 0xFFFD, 0xFFFD };
	static const uint32_t ucs4[] = { 0x41, 0x10FFFF, 0x110000, 0xFFFFFFFFu, 0xD800 };
	sqInt e, *s;
	double d;
	int64_t w;
	size_t k;

	(void)op; (void)ctx;
	CHECK(fake_is_int(tag) && fake_int_value(tag) == 5, "tag 5");
	CHECK(fake_class_of(args) == fakeArray && fake_size(args) == 29, "29 values (%zu)", fake_size(args));
	s = fake_body(args);
	CHECK(s[0] == fakeNil && s[1] == fakeTrue && s[2] == fakeFalse, "nil true false");
	CHECK(fake_is_int(s[3]) && fake_int_value(s[3]) == 42, "42");
	CHECK(fake_class_of(s[4]) == fakeLargePositiveInteger && fake_size(s[4]) == 8 && isInt(s[4], INT64_MAX), "INT64_MAX");
	CHECK(fake_class_of(s[5]) == fakeLargeNegativeInteger && fake_size(s[5]) == 8 && isInt(s[5], INT64_MIN), "INT64_MIN");
	CHECK(fake_is_int(s[6]) && fake_int_value(s[6]) == ((sqInt)1 << 60) - 1, "the largest SmallInteger");
	CHECK(fake_class_of(s[7]) == fakeLargePositiveInteger && isInt(s[7], (int64_t)1 << 60), "2^60 is large");
	CHECK(fake_is_float(s[8]) && (s[8] & 7) == 4 && fake_float_value(s[8]) == 1.5, "1.5 immediate");
	d = fake_float_value(s[9]);
	CHECK(fake_class_of(s[9]) == fakeFloat && isnan(d), "NaN boxed");
	CHECK(fake_class_of(s[10]) == fakeFloat && isinf(fake_float_value(s[10])) && fake_float_value(s[10]) > 0, "+inf");
	CHECK(fake_class_of(s[11]) == fakeFloat && isinf(fake_float_value(s[11])) && fake_float_value(s[11]) < 0, "-inf");
	CHECK((s[12] & 7) == 4 && sameBits(fake_float_value(s[12]), -0.0), "-0.0 immediate, sign kept");
	CHECK((s[13] & 7) == 4 && sameBits(fake_float_value(s[13]), 0.0), "+0.0 immediate");
	CHECK(fake_class_of(s[14]) == fakeFloat && fake_float_value(s[14]) == 1e300, "1e300 boxed");
	CHECK(isWide(s[15], wide1, 9), "UTF-8 above 0xFF: a WideString");
	CHECK(isString(s[16], fakeByteString, "ascii", 5), "ascii");
	CHECK(isString(s[17], fakeByteString, "caf\xE9", 4), "UTF-8 of Latin-1: a ByteString");
	CHECK(isWide(s[18], invalid, 13), "invalid UTF-8: U+FFFD for each invalid byte");
	CHECK(isString(s[19], fakeByteString, "", 0), "empty UTF-8");
	CHECK(isString(s[20], fakeByteString, "caf\xE9", 4), "Latin-1");
	CHECK(isString(s[21], fakeByteString, "", 0), "empty Latin-1");
	CHECK(isWide(s[22], ucs4, 5), "UCS-4 above 0x10FFFF kept");
	CHECK(isString(s[23], fakeByteString, "A\xE9", 2), "UCS-4 <= 0xFF: a ByteString");
	CHECK(isString(s[24], fakeByteString, "", 0), "empty UCS-4");
	CHECK(isString(s[25], fakeByteArray, "\0\1\377", 3), "bytes");
	CHECK(isString(s[26], fakeByteArray, "", 0), "empty bytes");
	e = s[27];
	CHECK(fake_class_of(e) == fakeArray && fake_size(e) == 7, "INTS: an Array of 7");
	if (fake_class_of(e) == fakeArray && fake_size(e) == 7) {
		static const int64_t ints[] = { 0, -1, INT64_MAX, INT64_MIN, ((int64_t)1 << 60) - 1, -((int64_t)1 << 60),
			(int64_t)1 << 60 };

		for (k = 0; k < 7; k++) {
			CHECK(fake_int64(fake_slot(e, k), &w) && w == ints[k], "INTS[%zu]", k);
		}
	}
	CHECK(fake_class_of(s[28]) == fakeArray && fake_size(s[28]) == 0, "empty INTS");
	return fake_int(7);
}

/* callArgs case 1 with answer, accept: the round trip {kind. value} */
static FakeAnswer
roundTrip(sqInt answer, uint32_t accept, sqInt *kind, sqInt *value)
{
	sqInt op = fake_op();
	sqInt args[4];
	FakeAnswer a;
	int k;

	args[0] = fake_int(1);
	args[1] = fake_int(1);
	args[2] = fake_int(accept);
	args[3] = op;
	a = fake_call(pCallArgs, 4, args);
	*kind = *value = 0;
	if (a.code || a.value != op) {
		return a;
	}
	fake_set_slot(op, OP_ANSWER, answer);
	fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
	a = fake_call(pCallArgs, 4, args);
	if (a.code == 0 && a.returned && fake_class_of(a.value) == fakeArray) {
		*kind = fake_slot(a.value, 0);
		*value = fake_slot(a.value, 1);
	} else if (a.code != 0) {
		/* refused: the op stays pending; its close aborts it */
		FakeAnswer c;

		k = (int)fake_int_value(fake_slot(op, OP_ID)) != 0;
		c = fake_call(pClose, 1, &op);
		CHECK(k && c.returned && fake_is_int(c.value) && fake_int_value(c.value) == CBK_ABORT,
		      "a refused answer leaves the op pending; its close aborts it");
	}
	return a;
}

static void
testConversions(void)
{
	static const uint32_t wideUnits[] = { 'a', 0x3B1, 0x10FFFF };
	static const uint32_t badUnits[] = { 'a', 0x110000, 0xD800 };
	static const uint32_t replaced[] = { 'a', 0xFFFD, 0xFFFD };
	sqInt op = fake_op(), args[4], kind, value, wide, array;
	sqInt items[3];
	FakeAnswer a;
	double d;
	int64_t w;
	volatile double zero = 0.0;

	/* every kind into objects (case 0) */
	args[0] = fake_int(0);
	args[1] = fake_int(5);
	args[2] = fake_int(CBK_ACCEPT(CBK_INT));
	args[3] = op;
	a = run(pCallArgs, 4, args, op, checkCase0, NULL);
	CHECK(a.code == 0 && fake_class_of(a.value) == fakeArray && fake_int_value(fake_slot(a.value, 0)) == CBK_INT
	      && fake_int_value(fake_slot(a.value, 1)) == 7, "case 0 round trip");
	CHECK(fake_int_value(fake_slot(op, OP_ID)) == 0 && fake_slot(op, OP_BUFFERS) == fakeNil
	      && fake_slot(op, OP_ARGS) == fakeNil, "a finished op object is fresh again");

	/* answers into C values and back */
#define RT(answer, accept, wantKind) (roundTrip((answer), (accept), &kind, &value), \
	fake_is_int(kind) && fake_int_value(kind) == (wantKind))
	CHECK(RT(fake_int(5), CBK_ACCEPT(CBK_INT), CBK_INT) && fake_int_value(value) == 5, "SmallInteger");
	CHECK(RT(fake_int(-5), CBK_ACCEPT(CBK_FLOAT), CBK_FLOAT) && fake_float_value(value) == -5.0, "Integer as FLOAT");
	CHECK(RT(fake_large(INT64_MAX, 0, 8), CBK_ACCEPT(CBK_INT), CBK_INT) && isInt(value, INT64_MAX), "INT64_MAX");
	CHECK(RT(fake_large((uint64_t)INT64_MIN, 1, 8), CBK_ACCEPT(CBK_INT), CBK_INT) && isInt(value, INT64_MIN), "INT64_MIN");
	a = roundTrip(fake_large(0, 0, 9), CBK_ACCEPT(CBK_INT) | CBK_ACCEPT(CBK_FLOAT), &kind, &value);
	CHECK(a.code == PrimErrCallbackError, "an Integer above int64: PrimErrCallbackError (%ld)", (long)a.code);
	a = roundTrip(fake_large((uint64_t)INT64_MAX + 1, 0, 8), CBK_ACCEPT(CBK_INT), &kind, &value);
	CHECK(a.code == PrimErrCallbackError, "2^63: PrimErrCallbackError");
	CHECK(RT(fake_boxed_float(zero / zero), CBK_ACCEPT(CBK_FLOAT), CBK_FLOAT) && isnan(fake_float_value(value)), "NaN");
	CHECK(RT(fake_small_float(-0.0), CBK_ACCEPT(CBK_FLOAT), CBK_FLOAT) && sameBits(fake_float_value(value), -0.0), "-0.0");
	CHECK(RT(fake_boxed_float(-1.0 / zero), CBK_ACCEPT(CBK_FLOAT), CBK_FLOAT) && isinf(fake_float_value(value)), "-inf");
	a = roundTrip(fake_small_float(2.5), CBK_ACCEPT(CBK_INT), &kind, &value);
	CHECK(a.code == PrimErrCallbackError, "a Float where an INT is expected: refused");
	CHECK(RT(fakeNil, CBK_ACCEPT(CBK_NIL), CBK_NIL) && value == fakeNil, "nil");
	a = roundTrip(fakeNil, CBK_ACCEPT(CBK_INT), &kind, &value);
	CHECK(a.code == PrimErrCallbackError, "nil where an INT is expected: refused");
	CHECK(RT(fakeTrue, CBK_ACCEPT(CBK_BOOL), CBK_BOOL) && value == fakeTrue, "true");
	CHECK(RT(fakeFalse, CBK_ACCEPT(CBK_BOOL), CBK_BOOL) && value == fakeFalse, "false");
	CHECK(RT(fake_bytes(fakeByteString, "caf\xE9", 4), CBK_ACCEPT(CBK_LATIN1), CBK_LATIN1)
	      && isString(value, fakeByteString, "caf\xE9", 4), "ByteString as LATIN1");
	CHECK(RT(fake_bytes(fakeByteString, "caf\xE9", 4), CBK_ACCEPT(CBK_UTF8), CBK_UTF8)
	      && isString(value, fakeByteString, "caf\xE9", 4), "ByteString as UTF8 and back");
	CHECK(RT(fake_bytes(fakeByteString, "ab", 2), CBK_ACCEPT(CBK_UCS4), CBK_UCS4)
	      && isString(value, fakeByteString, "ab", 2), "ByteString as UCS4");
	CHECK(RT(fake_bytes(fakeByteSymbol, "abc", 3), CBK_ACCEPT(CBK_LATIN1), CBK_LATIN1)
	      && isString(value, fakeByteString, "abc", 3), "ByteSymbol");
	CHECK(RT(fake_bytes(fakeByteString, "", 0), CBK_ACCEPT(CBK_UTF8), CBK_UTF8)
	      && isString(value, fakeByteString, "", 0), "empty string");
	wide = fake_words(fakeWideString, wideUnits, 3);
	CHECK(RT(wide, CBK_ACCEPT(CBK_UCS4), CBK_UCS4) && isWide(value, wideUnits, 3), "WideString as UCS4");
	CHECK(RT(wide, CBK_ACCEPT(CBK_UTF8), CBK_UTF8) && isWide(value, wideUnits, 3), "WideString as UTF8 and back");
	CHECK(RT(fake_words(fakeWideSymbol, wideUnits, 3), CBK_ACCEPT(CBK_UCS4), CBK_UCS4) && isWide(value, wideUnits, 3),
	      "WideSymbol");
	CHECK(RT(fake_words(fakeWideString, badUnits, 3), CBK_ACCEPT(CBK_UTF8), CBK_UTF8) && isWide(value, replaced, 3),
	      "no UTF-8 for a surrogate or above 0x10FFFF: U+FFFD");
	CHECK(RT(fake_bytes(fakeByteArray, "\0\1\2", 3), CBK_ACCEPT(CBK_BYTES), CBK_BYTES)
	      && isString(value, fakeByteArray, "\0\1\2", 3), "ByteArray");
	a = roundTrip(fake_bytes(fakeByteArray, "x", 1), CBK_ACCEPT(CBK_LATIN1), &kind, &value);
	CHECK(a.code == PrimErrCallbackError, "a ByteArray is no text");
	items[0] = fake_int(1);
	items[1] = fake_large(INT64_MAX, 0, 8);
	items[2] = fake_int(-3);
	array = fake_array(items, 3);
	CHECK(RT(array, CBK_ACCEPT(CBK_INTS), CBK_INTS) && fake_size(value) == 3 && fake_int64(fake_slot(value, 1), &w)
	      && w == INT64_MAX, "Array of Integers as INTS");
	items[1] = fakeNil;
	a = roundTrip(fake_array(items, 3), CBK_ACCEPT(CBK_INTS), &kind, &value);
	CHECK(a.code == PrimErrCallbackError, "an Array with a non-Integer: refused");
	a = roundTrip(fake_new(fakeFraction, 0), CBK_ACCEPT_ANY, &kind, &value);
	CHECK(a.code == PrimErrCallbackError, "an object of no kind: refused");
	a = roundTrip(fake_character('a'), CBK_ACCEPT_ANY, &kind, &value);
	CHECK(a.code == PrimErrCallbackError, "a Character: refused");
	a = roundTrip(fake_forwarder(), CBK_ACCEPT_ANY, &kind, &value);
	CHECK(a.code == PrimErrCallbackError, "a forwarder answer: refused (the VM follows it and retries)");
	d = 0;
	(void)d;
#undef RT
}

static sqInt
answerI(sqInt op, sqInt tag, sqInt args, void *ctx)
{
	(void)op; (void)tag; (void)ctx;
	return fake_slot(args, 0);
}

static void
testProtocol(void)
{
	sqInt op = fake_op(), op2, args[3], seq, id, live[CBK_MAX_OPS + 1];
	FakeAnswer a;
	int k;

	/* callN: 3 calls, sum 6 */
	args[0] = fake_int(3);
	args[1] = fake_int(1);
	args[2] = op;
	a = run(pCallN, 3, args, op, answerI, NULL);
	CHECK(a.code == 0 && fake_int_value(a.value) == 6, "callN 3: sum 6");

	/* a mismatched answer number is refused, the op stays pending */
	a = fake_call(pCallN, 3, args);
	CHECK(a.value == op, "pending");
	seq = fake_slot(op, OP_SEQ);
	id = fake_slot(op, OP_ID);
	fake_set_slot(op, OP_ANSWER, fake_int(1));
	fake_set_slot(op, OP_ANSWER_SEQ, fake_int(fake_int_value(seq) + 1));
	a = fake_call(pCallN, 3, args);
	CHECK(a.code == PrimErrInappropriate, "a mismatched answer number: PrimErrInappropriate");
	fake_set_slot(op, OP_ANSWER_SEQ, fake_int(fake_int_value(seq) - 1));
	a = fake_call(pCallN, 3, args);
	CHECK(a.code == PrimErrInappropriate, "an earlier answer number: PrimErrInappropriate");
	CHECK(fake_slot(op, OP_ID) == id, "still the same op");
	/* an op of another kind: refused */
	{
		sqInt nargs[4] = { fake_int(1), fake_int(1), fake_int(1), op };

		a = fake_call(pNest, 4, nargs);
		CHECK(a.code == PrimErrInappropriate, "an op of another kind: PrimErrInappropriate");
	}
	/* the right number then */
	fake_set_slot(op, OP_ANSWER_SEQ, seq);
	a = fake_call(pCallN, 3, args);
	CHECK(a.value == op && fake_int_value(fake_slot(op, OP_SEQ)) == fake_int_value(seq) + 1, "answered: next request");
	/* close: the body's result; again: nil; a send then: not found */
	a = fake_call(pClose, 1, &op);
	CHECK(a.returned && fake_int_value(a.value) == CBK_ABORT, "close of a pending op answers CBK_ABORT");
	a = fake_call(pClose, 1, &op);
	CHECK(a.returned && a.value == fakeNil, "close again: nil");
	CHECK(fake_slot(op, OP_ID) == id, "a closed op keeps its dead id");
	a = fake_call(pCallN, 3, args);
	CHECK(a.code == PrimErrNotFound, "a send with a closed op: PrimErrNotFound");
	/* a stale id (another nonce) */
	op2 = fake_op();
	fake_set_slot(op2, OP_ID, fake_int(((sqInt)1 << 56) | 12345));
	args[2] = op2;
	a = fake_call(pCallN, 3, args);
	CHECK(a.code == PrimErrNotFound, "a stale id: PrimErrNotFound");
	/* not an op */
	args[2] = fake_array(NULL, 0);
	a = fake_call(pCallN, 3, args);
	CHECK(a.code == PrimErrBadArgument, "not an op: PrimErrBadArgument");
	args[2] = fakeNil;
	a = fake_call(pCallN, 3, args);
	CHECK(a.code == PrimErrBadArgument, "nil op: PrimErrBadArgument");
	/* a bad wideProto */
	op2 = fake_op();
	fake_set_slot(op2, OP_WIDE, fake_bytes(fakeByteString, "", 0));
	args[2] = op2;
	a = fake_call(pCallN, 3, args);
	CHECK(a.code == PrimErrBadArgument, "a ByteString wideProto: PrimErrBadArgument");
	/* a live op whose wideProto a block replaced: its resend is refused
	   (agy u6 A10: wide text would arrive as ByteArrays), and goes on once
	   it is a wide prototype again */
	{
		sqInt live = fake_op(), proto = fake_slot(live, OP_WIDE);

		args[0] = fake_int(3);
		args[2] = live;
		a = fake_call(pCallN, 3, args);
		CHECK(a.value == live, "a live op pending");
		fake_set_slot(live, OP_WIDE, fake_bytes(fakeByteArray, "", 0));
		fake_set_slot(live, OP_ANSWER, fake_int(1));
		fake_set_slot(live, OP_ANSWER_SEQ, fake_slot(live, OP_SEQ));
		a = fake_call(pCallN, 3, args);
		CHECK(a.code == PrimErrBadArgument && cbk_core_live() == 1,
		      "a resend after the wideProto was replaced by a ByteArray: PrimErrBadArgument, the op pending (%ld)",
		      (long)a.code);
		fake_set_slot(live, OP_WIDE, proto);
		a = fake_call(pCallN, 3, args);
		CHECK(a.value == live, "the wideProto put back: resumed");
		a = fake_call(pClose, 1, &live);
		CHECK(a.returned && cbk_core_live() == 0, "closed");
	}

	/* 64 live ops, then PrimErrLimitExceeded; unload refused meanwhile */
	for (k = 0; k <= CBK_MAX_OPS; k++) {
		live[k] = fake_op();
		args[0] = fake_int(2);
		args[2] = live[k];
		a = fake_call(pCallN, 3, args);
		if (k < CBK_MAX_OPS) {
			CHECK(a.value == live[k], "live op %d pending", k);
		} else {
			CHECK(a.code == PrimErrLimitExceeded, "the 65th op: PrimErrLimitExceeded (%ld)", (long)a.code);
		}
	}
	CHECK(((sqInt (*)(void))lookup("shutdownModule"))() == 0, "unload refused while ops are live");
	for (k = 0; k < CBK_MAX_OPS; k++) {
		a = fake_call(pClose, 1, &live[k]);
		CHECK(a.returned && fake_int_value(a.value) == CBK_ABORT, "close %d", k);
	}
	CHECK(cbk_core_live() == 0, "none live");
}

static void
testSink(void)
{
	sqInt op = fake_op(), values = fake_new(fakeArray, 12), args[6], e;
	FakeAnswer a;
	int64_t w;
	char text[16];
	int k, allocations;

	args[0] = fake_int(10);
	args[1] = values;
	args[2] = fake_int(2);
	args[3] = fake_int(3);
	args[4] = fake_int(1000);
	args[5] = op;
	a = run(pSink, 6, args, op, answerI, NULL);
	CHECK(a.code == 0 && fake_int_value(a.value) == 10, "sink of 10");
	for (k = 1; k <= 10; k++) {
		e = fake_slot(values, (size_t)k - 1);
		switch (k % 4) {
		case 1: CHECK(fake_int64(e, &w) && w == ((int64_t)1 << 62) + k, "sink %d: large", k); break;
		case 2: CHECK(fake_class_of(e) == fakeFloat && fake_float_value(e) == (double)k * 1e-300, "sink %d: boxed", k); break;
		case 3:
			snprintf(text, sizeof text, "s%d", k);
			CHECK(isString(e, fakeByteString, text, strlen(text)), "sink %d: string", k);
			break;
		default: CHECK(fake_class_of(e) == fakeArray && fake_slot(e, 0) == fake_int(k), "sink %d: Array", k); break;
		}
	}
	CHECK(fake_slot(values, 10) == fakeNil, "nothing past n");
	/* the request carries a ByteArray of 1000 zero bytes */
	a = fake_call(pSink, 6, args);
	CHECK(a.value == op && fake_size(fake_slot(fake_slot(op, OP_ARGS), 1)) == 1000, "the request's ByteArray");
	/* a forwarder in op.buffers: refused before the resume */
	fake_set_slot(fake_slot(op, OP_BUFFERS), 0, fake_forwarder());
	fake_set_slot(op, OP_ANSWER, fake_int(3));
	fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
	a = fake_call(pSink, 6, args);
	CHECK(a.code == PrimErrBadArgument, "a forwarded destination: PrimErrBadArgument (the VM follows, retries)");
	fake_set_slot(fake_slot(op, OP_BUFFERS), 0, values);	/* (the VM's following) */
	a = fake_call(pSink, 6, args);
	CHECK(a.value == op, "followed: resumed");
	/* destinations the image changed while the block ran (the kind's
	   destinationsValid): refused before the resume, nothing written; the
	   op stays pending, and its close sees no destination */
	{
		sqInt roValues = fake_new(fakeArray, 12), small = fake_new(fakeArray, 2), before = fake_slot(values, 5);

		fake_set_immutable(roValues, 1);
		fake_set_slot(fake_slot(op, OP_BUFFERS), 0, roValues);
		fake_set_slot(op, OP_ANSWER, fake_int(6));
		fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
		a = fake_call(pSink, 6, args);
		CHECK(a.code == PrimErrBadArgument && fake_slot(roValues, 5) == fakeNil && cbk_core_live() == 1,
		      "a read-only Array put in op.buffers: PrimErrBadArgument, nothing written, the op pending (%ld)",
		      (long)a.code);
		fake_set_slot(fake_slot(op, OP_BUFFERS), 0, small);
		a = fake_call(pSink, 6, args);
		CHECK(a.code == PrimErrBadArgument && fake_slot(small, 1) == fakeNil,
		      "an Array too small for the batch: PrimErrBadArgument (%ld)", (long)a.code);
		fake_set_slot(fake_slot(op, OP_BUFFERS), 0, fake_bytes(fakeByteArray, "12345678901234567890", 20));
		a = fake_call(pSink, 6, args);
		CHECK(a.code == PrimErrBadArgument, "a ByteArray in place of the Array: PrimErrBadArgument (%ld)", (long)a.code);
		fake_set_slot(fake_slot(op, OP_BUFFERS), 0, roValues);
		a = fake_call(pClose, 1, &op);
		CHECK(a.returned && cbk_core_live() == 0 && fake_slot(roValues, 5) == fakeNil && fake_slot(values, 5) == before
		      && fake_protocol_errors() == 0, "closed with refused destinations: freed, nothing written");
	}
	/* an allocation failure in the sink: the sink aborts the op, the
	   primitive fails, the op is freed */
	op = fake_op();
	args[3] = fake_int(0);
	args[4] = fake_int(0);
	args[5] = op;
	fake_set_budget(3);
	a = fake_call(pSink, 6, args);
	allocations = a.allocations;
	fake_set_budget(-1);
	CHECK(a.code == 0 && a.value == op && fake_int_value(fake_slot(op, OP_ID)) == 0 && cbk_core_live() == 0
	      && fake_is_int(fake_slot(op, OP_ARGS)) && fake_int_value(fake_slot(op, OP_ARGS)) >= (1 << 20)
	      && fake_int_value(fake_slot(op, OP_SEQ)) == 0 && fake_int_value(fake_slot(op, OP_ANSWER_SEQ)) == 0,
	      "an allocation failure of the sink: the op answered fresh with the bytes to make room for, freed, no "
	      "PrimErrNoMemory (%ld, %d allocations)", (long)a.code, allocations);
	/* the image makes room and sends it again: the sink starts afresh and ends */
	a = run(pSink, 6, args, op, answerI, NULL);
	CHECK(a.code == 0 && fake_is_int(a.value) && cbk_core_live() == 0, "made room: the sink ran to its end");
	/* no room even for op.buffers: the same answer before anything runs */
	op = fake_op();
	args[5] = op;
	fake_set_budget(0);
	a = fake_call(pSink, 6, args);
	fake_set_budget(-1);
	CHECK(a.code == 0 && a.value == op && fake_int_value(fake_slot(op, OP_ID)) == 0 && cbk_core_live() == 0
	      && fake_is_int(fake_slot(op, OP_ARGS)), "no room for op.buffers: the op answered fresh (%ld)", (long)a.code);
	/* a request the kit stack cannot make: the op stays pending, requestArgs
	   the bytes it needs; the resend makes it on the VM stack */
	op = fake_op();
	args[3] = fake_int(3);
	args[4] = fake_int(1000);
	args[5] = op;
	fake_set_budget(5);
	a = fake_call(pSink, 6, args);
	fake_set_budget(-1);
	CHECK(a.code == 0 && a.value == op && fake_int_value(fake_slot(op, OP_ID)) != 0 && cbk_core_live() == 1
	      && fake_is_int(fake_slot(op, OP_ARGS)) && fake_int_value(fake_slot(op, OP_ARGS)) >= 1000
	      && fake_slot(op, OP_SEQ) == fake_slot(op, OP_ANSWER_SEQ),
	      "a request without room: the op answered, requestArgs %ld bytes, requestSeq unchanged",
	      (long)fake_int_value(fake_slot(op, OP_ARGS)));
	fake_set_budget(0);
	a = fake_call(pSink, 6, args);
	fake_set_budget(-1);
	CHECK(a.code == 0 && a.value == op && fake_is_int(fake_slot(op, OP_ARGS)) && cbk_core_live() == 1,
	      "still no room: the op answered again, still pending");
	/* the wideProto replaced before the request is made on the VM stack:
	   refused as for any resend (agy's w4 review, A3), the op pending */
	{
		sqInt proto = fake_slot(op, OP_WIDE);

		fake_set_slot(op, OP_WIDE, fake_bytes(fakeByteArray, "", 0));
		a = fake_call(pSink, 6, args);
		CHECK(a.code == PrimErrBadArgument && cbk_core_live() == 1 && fake_is_int(fake_slot(op, OP_ARGS)),
		      "a request without room, the wideProto replaced: PrimErrBadArgument, the op pending (%ld)", (long)a.code);
		fake_set_slot(op, OP_WIDE, proto);
	}
	a = run(pSink, 6, args, op, answerI, NULL);
	CHECK(a.code == 0 && fake_int_value(a.value) == 10 && cbk_core_live() == 0,
	      "room again: the request made on the VM stack, the sink goes on to its end");
	/* immutable values: refused before the op */
	fake_set_immutable(values, 1);
	op = fake_op();
	args[5] = op;
	a = fake_call(pSink, 6, args);
	CHECK(a.code == PrimErrNoModification, "immutable destination");
	fake_set_immutable(values, 0);
}

typedef struct {
	int depth;
	long leaves;
	int maxLive;
} NestCtx;

static sqInt
nestAnswer(sqInt op, sqInt tag, sqInt args, void *ctx)
{
	NestCtx *n = ctx;
	int64_t depth = fake_int_value(fake_slot(args, 0));
	sqInt inner, nargs[4];
	FakeAnswer a;

	(void)op; (void)tag;
	if (cbk_core_live() > n->maxLive) {
		n->maxLive = cbk_core_live();
	}
	if (depth == 0) {
		n->leaves++;
		return fake_int(1);
	}
	inner = fake_op();
	nargs[0] = fake_int(depth - 1);
	nargs[1] = fake_int(2);
	nargs[2] = fake_int(1);
	nargs[3] = inner;
	a = run(pNest, 4, nargs, inner, nestAnswer, ctx);
	return a.code == 0 ? a.value : fake_int(-1000000);
}

/* An answer of 64 bits that no SmallInteger holds */
static sqInt
answerLarge(sqInt op, sqInt tag, sqInt args, void *ctx)
{
	(void)op; (void)tag; (void)args;
	return *(int *)ctx ? fake_large((uint64_t)INT64_MIN, 1, 8) : fake_large(INT64_MAX, 0, 8);
}

static void
testNestDepthThread(void)
{
	NestCtx n;
	sqInt op = fake_op(), args[4];
	FakeAnswer a;
	int levels = quick ? 6 : 12;

	memset(&n, 0, sizeof n);
	args[0] = fake_int(levels);
	args[1] = fake_int(2);
	args[2] = fake_int(1);
	args[3] = op;
	a = run(pNest, 4, args, op, nestAnswer, &n);
	CHECK(a.code == 0 && fake_int_value(a.value) == (1L << (levels + 1)) && n.leaves == (2L << levels),
	      "nest %d levels: %ld leaves, sum %ld", levels, n.leaves, (long)fake_int_value(a.value));
	CHECK(n.maxLive == levels + 1, "at most %d live ops (%d)", levels + 1, n.maxLive);
	CHECK(cbk_core_live() == 0, "none live after the nest");

	op = fake_op();
	args[0] = fake_int(200 * 1024);
	args[1] = fake_int(1);
	args[2] = op;
	a = run(pDepth, 3, args, op, answerI, NULL);
	CHECK(a.code == 0 && fake_class_of(a.value) == fakeArray, "depth 200 KiB");
	if (a.code == 0) {
#if !defined(_WIN32)
		CHECK(fake_int_value(fake_slot(a.value, 1)) >= 200 * 1024
		      && fake_int_value(fake_slot(a.value, 1)) <= fake_int_value(fake_slot(a.value, 2)),
		      "stack used %ld of %ld", (long)fake_int_value(fake_slot(a.value, 1)),
		      (long)fake_int_value(fake_slot(a.value, 2)));
#endif
		CHECK(fake_int_value(fake_slot(a.value, 0)) == 200 * 1024, "answer at the bottom");
	}
	args[0] = fake_int(256 * 1024);
	a = fake_call(pDepth, 3, args);
	CHECK(a.code == PrimErrBadArgument, "depth beyond the stack: refused");

	op = fake_op();
	args[0] = fake_int(1);
	args[1] = op;
	a = run(pWrongThread, 2, args, op, answerI, NULL);
	CHECK(a.code == 0 && fake_int_value(fake_slot(a.value, 0)) == CBK_WRONG_THREAD
	      && fake_int_value(fake_slot(a.value, 1)) == 2, "wrong thread: CBK_WRONG_THREAD, then the body's own call");
	/* answers of 64 bits come back as LargeIntegers (agy u6 A16: the
	   primitives made them with integerObjectOf, which keeps 61 bits) */
	{
		int negative = 1;
		int64_t w;

		op = fake_op();
		args[0] = fake_int(1);
		args[1] = op;
		a = run(pWrongThread, 2, args, op, answerLarge, &negative);
		CHECK(a.code == 0 && fake_int64(fake_slot(a.value, 1), &w) && w == INT64_MIN, "wrong thread: an answer INT64_MIN back");
		negative = 0;
		op = fake_op();
		args[0] = fake_int(64 * 1024);
		args[1] = fake_int(1);
		args[2] = op;
		a = run(pDepth, 3, args, op, answerLarge, &negative);
		CHECK(a.code == 0 && fake_class_of(a.value) == fakeArray && fake_int64(fake_slot(a.value, 0), &w) && w == INT64_MAX,
		      "depth: an answer INT64_MAX back");
	}
}

static void
testProbeAndInfo(void)
{
	sqInt op = fake_op(), values = fake_new(fakeArray, 1), lim = fake_new(fakeWordArray, 8);
	sqInt hdr = fake_new(fakeWordArray, 10), wide = fake_new(fakeWideString, 0), stmt, args[7], info;
	FakeAnswer a;

	a = fake_call(pProbeOpen, 1, (sqInt[]){ fake_int(5) });
	stmt = a.value;
	args[0] = stmt; args[1] = values; args[2] = fake_int(1); args[3] = lim; args[4] = hdr; args[5] = wide;
	args[6] = fakeNil;
	a = fake_call(pProbeStep, 7, args);
	CHECK(a.code == 0 && fake_int_value(a.value) == 101, "probe step, op nil: 101");
	args[6] = op;
	a = fake_call(pProbeStep, 7, args);
	CHECK(a.value == op && fake_size(fake_slot(op, OP_BUFFERS)) == 2
	      && fake_slot(fake_slot(op, OP_BUFFERS), 0) == values && fake_slot(fake_slot(op, OP_BUFFERS), 1) == hdr,
	      "probe step: destinations values and header in op.buffers");
	a = fake_call(pProbeClose, 1, &stmt);
	CHECK(a.code == PrimErrInappropriate, "a busy statement's close: refused (R-K6)");
	fake_set_slot(op, OP_ANSWER, fake_slot(fake_slot(op, OP_ARGS), 0));
	fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
	a = run(pProbeStep, 7, args, op, answerI, NULL);
	CHECK(a.code == 0 && fake_int_value(a.value) == 101 && ((uint32_t *)fake_body(hdr))[0] == 5,
	      "probe step: 5 calls, header 5");
	a = fake_call(pProbeClose, 1, &stmt);
	CHECK(a.code == 0, "closed once free");

	/* another plugin linked with the same copy of the kit (the builtins of
	   a VM: Emscripten) declares its kinds in its own file: this file is
	   one; the test plugin's info keeps its own 7 kinds */
	{
		static const cbk_kind_config otherPluginKind = { "other plugin", 64 * 1024, 8, 0, 0, NULL, NULL };
		static const cbk_kind_config *const otherPluginKinds[1] = { &otherPluginKind };

		cbk_declare_kinds(otherPluginKinds, 1);
	}
	a = fake_call(pInfo, 0, NULL);
	info = a.value;
	CHECK(a.code == 0 && fake_class_of(info) == fakeArray && fake_size(info) == 8, "info: 8 slots");
	if (a.code == 0 && fake_size(info) == 8) {
		CHECK(isString(fake_slot(info, 0), fakeByteString, "coroutine", 9), "info: coroutine");
		CHECK(fake_int_value(fake_slot(info, 1)) == 0 && fake_int_value(fake_slot(info, 2)) == CBK_MAX_OPS, "info: 0 of 64");
		CHECK(fake_size(fake_slot(info, 5)) == 7 && fake_int_value(fake_slot(fake_slot(fake_slot(info, 5), 0), 1)) == 256 * 1024,
		      "info: 7 kinds of 256 KiB");
		CHECK(fake_int_value(fake_slot(info, 6)) == CBK_OP_LAYOUT_VERSION, "info: layout version");
		CHECK(fake_is_object(fake_slot(info, 7)) && fake_class_of(fake_slot(info, 7)) == fakeByteString, "info: switch name");
	}
}

/* An operation of a kind that is not the test plugin's (another plugin of
   the same kit copy: Emscripten's builtins), pending at one request */
typedef struct { int x; } StrayState;
static const cbk_kind_config strayKind = { "stray", 64 * 1024, sizeof(StrayState), 0, 0, NULL, NULL };
extern struct VirtualMachine *strayVM;
struct VirtualMachine *strayVM;

static int
strayBody(cbk_op *op, void *s)
{
	cbk_value v, answer;

	(void)s;
	v.kind = CBK_INT;
	v.u.i = 1;
	return cbk_call(op, 1, &v, 1, CBK_ACCEPT(CBK_INT), &answer);
}

static sqInt
strayPrimitive(void)
{
	int result;
	sqInt rc = cbk_run(&strayKind, 0, 0, strayBody, NULL, &result);

	if (rc == CBK_RUN_FAILED) {
		return 0;
	}
	if (rc == CBK_RUN_PENDING) {
		return cbk_return_pending(0);
	}
	cbk_release();
	return strayVM->methodReturnValue(strayVM->integerObjectOf(result));
}

/* An operation whose body, unwinding after its close, makes an object
   that object memory refuses (agy u6 A8: primitiveCallbackClose then
   answered with the failure still set; no body of the test plugin nor of
   the SQLitePlugin allocates there today) */
static const cbk_kind_config closeAllocKind = { "close alloc", 64 * 1024, sizeof(StrayState), 0, 0, NULL, NULL };

static int
closeAllocBody(cbk_op *op, void *s)
{
	cbk_value v, answer;
	int rc;

	(void)s;
	v.kind = CBK_INT;
	v.u.i = 1;
	rc = cbk_call(op, 1, &v, 1, CBK_ACCEPT(CBK_INT), &answer);
	if (rc != CBK_OK) {
		strayVM->instantiateClassindexableSize(strayVM->classArray(), 4);
	}
	return rc;
}

static sqInt
closeAllocPrimitive(void)
{
	int result;
	sqInt rc = cbk_run(&closeAllocKind, 0, 0, closeAllocBody, NULL, &result);

	if (rc == CBK_RUN_FAILED) {
		return 0;
	}
	if (rc == CBK_RUN_PENDING) {
		return cbk_return_pending(0);
	}
	cbk_release();
	return strayVM->methodReturnValue(strayVM->integerObjectOf(result));
}

static void
testCloseAfterAFailedAllocation(void)
{
	sqInt op = fake_op();
	FakeAnswer a;

	a = fake_call(closeAllocPrimitive, 1, &op);
	CHECK(a.value == op && cbk_core_live() == 1, "an op pending");
	fake_set_budget(0);
	a = fake_call(pClose, 1, &op);
	fake_set_budget(-1);
	CHECK(a.code == 0 && a.returned && fake_is_int(a.value) && fake_int_value(a.value) == CBK_ABORT && cbk_core_live() == 0,
	      "the close of an op whose unwinding body could not allocate: CBK_ABORT, no failure (%ld)", (long)a.code);
	a = fake_call(pClose, 1, &op);
	CHECK(a.code == 0 && a.returned && a.value == fakeNil, "closed: nil");
}

/* The kit's resume primitive (SPEC 4.6): it finishes an operation as its
   own primitive does, and makes every check of a resend */
static void
testResume(void)
{
	sqInt op = fake_op(), args[7], rargs[2], values, seq, seq0, live, inner;
	FakeAnswer a;

	/* callN 5 by resumes: the same sum, the op fresh again at the end */
	args[0] = fake_int(5);
	args[1] = fake_int(1);
	args[2] = op;
	a = fake_call(pCallN, 3, args);
	seq0 = fake_int_value(fake_slot(op, OP_SEQ));
	CHECK(a.value == op && seq0 > 0, "the first send starts the op (a request)");
	rargs[0] = op;
	for (seq = 1; seq <= 5; seq++) {
		fake_set_slot(op, OP_ANSWER, fake_int(10 * seq));
		fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
		rargs[1] = fake_int(seq);	/* the argument is the answer, not the slot */
		a = fake_call(pResume, 2, rargs);
		if (seq < 5) {
			CHECK(a.code == 0 && a.value == op && fake_int_value(fake_slot(op, OP_SEQ)) == seq0 + seq,
			      "resume %ld: the next request", (long)seq);
		}
	}
	CHECK(a.code == 0 && fake_is_int(a.value) && fake_int_value(a.value) == 15 && fake_int_value(fake_slot(op, OP_ID)) == 0
	      && fake_slot(op, OP_BUFFERS) == fakeNil && cbk_core_live() == 0,
	      "the last resume answers callN's sum of the arguments (15: %ld), the op fresh", (long)fake_int_value(a.value));
	/* a fresh op: nothing to resume */
	rargs[0] = fake_op();
	rargs[1] = fake_int(1);
	a = fake_call(pResume, 2, rargs);
	CHECK(a.code == PrimErrInappropriate, "the resume of a fresh op: PrimErrInappropriate (%ld)", (long)a.code);
	/* not an op, the wrong argument count */
	rargs[0] = fake_array(NULL, 0);
	a = fake_call(pResume, 2, rargs);
	CHECK(a.code == PrimErrBadArgument, "the resume of no op: PrimErrBadArgument");
	a = fake_call(pResume, 1, rargs);
	CHECK(a.code == PrimErrBadNumArgs, "a resume of one argument: PrimErrBadNumArgs");
	/* the answer's number checked as at a resend */
	op = fake_op();
	args[0] = fake_int(3);
	args[2] = op;
	a = fake_call(pCallN, 3, args);
	seq = fake_slot(op, OP_SEQ);
	fake_set_slot(op, OP_ANSWER_SEQ, fake_int(fake_int_value(seq) + 1));
	rargs[0] = op;
	rargs[1] = fake_int(1);
	a = fake_call(pResume, 2, rargs);
	CHECK(a.code == PrimErrInappropriate && cbk_core_live() == 1, "a mismatched answer number: PrimErrInappropriate, pending");
	/* a bad answer: PrimErrCallbackError, the op pending */
	fake_set_slot(op, OP_ANSWER_SEQ, seq);
	rargs[1] = fakeNil;
	a = fake_call(pResume, 2, rargs);
	CHECK(a.code == PrimErrCallbackError && cbk_core_live() == 1, "a bad answer: PrimErrCallbackError, pending");
	/* the wideProto replaced: refused */
	{
		sqInt proto = fake_slot(op, OP_WIDE);

		fake_set_slot(op, OP_WIDE, fake_bytes(fakeByteArray, "", 0));
		rargs[1] = fake_int(1);
		a = fake_call(pResume, 2, rargs);
		CHECK(a.code == PrimErrBadArgument && cbk_core_live() == 1, "the wideProto replaced: PrimErrBadArgument (%ld)",
		      (long)a.code);
		fake_set_slot(op, OP_WIDE, proto);
	}
	/* an op of the LIFO-blocked kind is covered by SQLite's gluetest; a
	   closed op: not found */
	a = fake_call(pClose, 1, &op);
	CHECK(a.returned && fake_int_value(a.value) == CBK_ABORT, "closed");
	a = fake_call(pResume, 2, rargs);
	CHECK(a.code == PrimErrNotFound, "the resume of a closed op: PrimErrNotFound (%ld)", (long)a.code);
	/* destinations changed while the block ran: refused at the resume,
	   nothing written, pending */
	values = fake_new(fakeArray, 12);
	op = fake_op();
	args[0] = fake_int(10); args[1] = values; args[2] = fake_int(2); args[3] = fake_int(3); args[4] = fake_int(0);
	args[5] = op;
	a = fake_call(pSink, 6, args);
	CHECK(a.value == op, "sink pending");
	{
		sqInt ro = fake_new(fakeArray, 12);

		fake_set_immutable(ro, 1);
		fake_set_slot(fake_slot(op, OP_BUFFERS), 0, ro);
		fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
		rargs[0] = op;
		rargs[1] = fake_int(3);
		a = fake_call(pResume, 2, rargs);
		CHECK(a.code == PrimErrBadArgument && fake_slot(ro, 4) == fakeNil && cbk_core_live() == 1,
		      "a read-only destination put in op.buffers: the resume refuses it (%ld)", (long)a.code);
		fake_set_slot(fake_slot(op, OP_BUFFERS), 0, fake_forwarder());
		a = fake_call(pResume, 2, rargs);
		CHECK(a.code == PrimErrBadArgument, "a forwarded destination: refused (the VM follows, retries)");
		fake_set_slot(fake_slot(op, OP_BUFFERS), 0, values);
		a = fake_call(pResume, 2, rargs);
		CHECK(a.value == op, "the destination back: resumed");
		rargs[1] = fake_int(6);
		fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
		fake_set_slot(op, OP_ANSWER, fake_int(6));
		a = fake_call(pResume, 2, rargs);
		CHECK(a.value == op, "resumed again");
		rargs[1] = fake_int(9);
		fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
		a = fake_call(pResume, 2, rargs);
		CHECK(a.code == 0 && fake_is_int(a.value) && fake_int_value(a.value) == 10 && fake_slot(values, 9) != fakeNil
		      && cbk_core_live() == 0, "the sink finished by the resume: answers 10, values written");
	}
	/* a request without room is made by the resume (the answer ignored) */
	op = fake_op();
	args[3] = fake_int(3); args[4] = fake_int(1000); args[5] = op;
	fake_set_budget(5);
	a = fake_call(pSink, 6, args);
	fake_set_budget(-1);
	CHECK(a.value == op && fake_is_int(fake_slot(op, OP_ARGS)) && cbk_core_live() == 1, "a request without room");
	rargs[0] = op;
	rargs[1] = fakeNil;
	a = fake_call(pResume, 2, rargs);
	CHECK(a.value == op && fake_class_of(fake_slot(op, OP_ARGS)) == fakeArray && fake_slot(op, OP_SEQ) != fake_slot(op, OP_ANSWER_SEQ),
	      "the resume makes the request on the VM stack");
	a = fake_call(pClose, 1, &op);
	CHECK(a.returned && cbk_core_live() == 0, "closed");
	/* an op of a kind that is not the plugin's: refused, still pending */
	live = fake_op();
	a = fake_call(strayPrimitive, 1, &live);
	CHECK(a.value == live && cbk_core_live() == 1, "a stray op pending");
	fake_set_slot(live, OP_ANSWER_SEQ, fake_slot(live, OP_SEQ));
	rargs[0] = live;
	rargs[1] = fake_int(7);
	a = fake_call(pResume, 2, rargs);
	CHECK(a.code == PrimErrInappropriate && cbk_core_live() == 1, "an op of another plugin's kind: PrimErrInappropriate (%ld)",
	      (long)a.code);
	fake_set_slot(live, OP_ANSWER, fake_int(7));
	a = fake_call(strayPrimitive, 1, &live);
	CHECK(a.code == 0 && fake_int_value(a.value) == CBK_OK && cbk_core_live() == 0, "its own primitive resumes it");
	/* nested: an inner op resumed while the outer one waits (the test
	   plugin's ops are of no LIFO group) */
	op = fake_op();
	args[0] = fake_int(2);
	args[1] = fake_int(1);
	args[2] = op;
	a = fake_call(pCallN, 3, args);
	inner = fake_op();
	{
		sqInt iargs[3] = { fake_int(2), fake_int(1), inner };

		a = fake_call(pCallN, 3, iargs);
		CHECK(a.value == inner && cbk_core_live() == 2, "inner pending");
		fake_set_slot(inner, OP_ANSWER_SEQ, fake_slot(inner, OP_SEQ));
		rargs[0] = inner;
		rargs[1] = fake_int(4);
		a = fake_call(pResume, 2, rargs);
		fake_set_slot(inner, OP_ANSWER_SEQ, fake_slot(inner, OP_SEQ));
		a = fake_call(pResume, 2, rargs);
		CHECK(a.code == 0 && fake_int_value(a.value) == 8 && cbk_core_live() == 1, "inner finished by resumes: 8");
	}
	fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
	rargs[0] = op;
	rargs[1] = fake_int(8);
	a = fake_call(pResume, 2, rargs);
	fake_set_slot(op, OP_ANSWER_SEQ, fake_slot(op, OP_SEQ));
	a = fake_call(pResume, 2, rargs);
	CHECK(a.code == 0 && fake_int_value(a.value) == 16 && cbk_core_live() == 0, "outer finished by resumes: 16");
	/* the probe step (SQLite's arity) finished by a resume writes its header */
	{
		sqInt v1 = fake_new(fakeArray, 1), lim = fake_new(fakeWordArray, 8), hdr = fake_new(fakeWordArray, 10), stmt;

		a = fake_call(pProbeOpen, 1, (sqInt[]){ fake_int(3) });
		stmt = a.value;
		op = fake_op();
		args[0] = stmt; args[1] = v1; args[2] = fake_int(1); args[3] = lim; args[4] = hdr;
		args[5] = fake_new(fakeWideString, 0); args[6] = op;
		useResume = 1;
		a = run(pProbeStep, 7, args, op, answerI, NULL);
		useResume = 0;
		CHECK(a.code == 0 && fake_int_value(a.value) == 101 && ((uint32_t *)fake_body(hdr))[0] == 3,
		      "probe step by resumes: 101, header 3");
		a = fake_call(pProbeClose, 1, &stmt);
		CHECK(a.code == 0, "probe closed");
	}
	CHECK(fake_protocol_errors() == 0, "no protocol error in the resumes (first: %s)", fake_last_error());
}

/* A primitive of this test with a body that breaks R-K2: the fake VM must
   see it */
typedef struct { int x; } PlantState;
static const cbk_kind_config plantKind = { "planted", 64 * 1024, sizeof(PlantState), 0, 0, NULL, NULL };
extern struct VirtualMachine *plantVM;
struct VirtualMachine *plantVM;

static int
plantedBody(cbk_op *op, void *s)
{
	(void)op; (void)s;
	plantVM->stackValue(0);		/* forbidden on a kit stack */
	return 0;
}

static sqInt
plantedPrimitive(void)
{
	int result;
	sqInt rc = cbk_run(&plantKind, 0, 0, plantedBody, NULL, &result);

	if (rc == CBK_RUN_FAILED) {
		return 0;
	}
	if (rc == CBK_RUN_PENDING) {
		return cbk_return_pending(0);
	}
	cbk_release();
	return plantVM->methodReturnValue(plantVM->nilObject());
}

static void
glueTests(void)
{
	struct VirtualMachine *vm = fake_init();
	int before;
	sqInt op;

	plantVM = vm;
	strayVM = vm;
	CHECK(((sqInt (*)(struct VirtualMachine *))lookup("setInterpreter"))(vm) == 1, "setInterpreter");
	CHECK(((sqInt (*)(void))lookup("initialiseModule"))() == 1, "initialiseModule");
	pCallN = (Prim)lookup("primitiveCallN");
	pCallArgs = (Prim)lookup("primitiveCallArgs");
	pNest = (Prim)lookup("primitiveNest");
	pDepth = (Prim)lookup("primitiveDepth");
	pSink = (Prim)lookup("primitiveSink");
	pWrongThread = (Prim)lookup("primitiveWrongThread");
	pProbeOpen = (Prim)lookup("primitiveProbeOpen");
	pProbeClose = (Prim)lookup("primitiveProbeClose");
	pProbeStep = (Prim)lookup("primitiveProbeStep");
	pClose = (Prim)lookup("primitiveCallbackClose");
	pInfo = (Prim)lookup("primitiveCallbackInfo");
	pResume = (Prim)lookup("primitiveCallbackResume");
	printf("-- glue: backend %s\n", cbk_core_backend_name());
	if (cbk_core_backend() != CBK_BACKEND_COROUTINE) {
		sqInt args[7], values = fake_new(fakeArray, 1), stmt;
		FakeAnswer a;

		op = fake_op();
		args[0] = fake_int(3); args[1] = fake_int(1); args[2] = op;
		a = fake_call(pCallN, 3, args);
		CHECK(a.code == PrimErrUnsupported, "no backend: PrimErrUnsupported (%ld)", (long)a.code);
		a = fake_call(pProbeOpen, 1, (sqInt[]){ fake_int(1) });
		stmt = a.value;
		args[0] = stmt; args[1] = values; args[2] = fake_int(1); args[3] = fake_new(fakeWordArray, 8);
		args[4] = fake_new(fakeWordArray, 10); args[5] = fake_new(fakeWideString, 0); args[6] = fakeNil;
		a = fake_call(pProbeStep, 7, args);
		CHECK(a.code == 0 && fake_int_value(a.value) == 101, "no backend: the nil-op step works");
		{
			/* another builtin plugin of the same kit copy declares its kinds:
			   the test plugin's info keeps its own (the Emscripten case) */
			static const cbk_kind_config otherPluginKind = { "other plugin", 64 * 1024, 8, 0, 0, NULL, NULL };
			static const cbk_kind_config *const otherPluginKinds[1] = { &otherPluginKind };

			cbk_declare_kinds(otherPluginKinds, 1);
		}
		a = fake_call(pInfo, 0, NULL);
		CHECK(a.code == 0 && isString(fake_slot(a.value, 0), fakeByteString, "none", 4), "info: none");
		CHECK(a.code == 0 && fake_size(fake_slot(a.value, 5)) == 7, "info: the test plugin's 7 kinds, not another plugin's");
	} else {
		testConversions();
		testProtocol();
		testSink();
		testNestDepthThread();
		testProbeAndInfo();
		testResume();
		testCloseAfterAFailedAllocation();
		/* the tests that run operations to their end, again with the
		   resume primitive (the image's way since SPEC 4.6) */
		printf("-- glue: again with the resume primitive\n");
		useResume = 1;
		testConversions();
		testSink();
		testNestDepthThread();
		useResume = 0;
		CHECK(fake_violations() == 0, "no forbidden proxy call on a kit stack (last: %s)", fake_last_violation());
		/* the planted forbidden call is seen */
		before = fake_violations();
		op = fake_op();
		fake_call(plantedPrimitive, 1, &op);
		CHECK(fake_violations() == before + 1 && strcmp(fake_last_violation(), "stackValue") == 0,
		      "a planted stackValue on a kit stack is caught (%d, %s)", fake_violations() - before, fake_last_violation());
	}
	CHECK(fake_protocol_errors() == 0, "no protocol error (first: %s)", fake_last_error());
	CHECK(((sqInt (*)(void))lookup("shutdownModule"))() == 1, "unload once nothing is live");
}

#endif /* CBK_TEST_GLUE */


int
main(int argc, char **argv)
{
	int k;

	for (k = 1; k < argc; k++) {
		if (strcmp(argv[k], "--quick") == 0) {
			quick = 1;
		}
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	cbk_core_setup((uint64_t)time(NULL), getenv("PHARO_CBK_BACKEND"));
	coreTests();
#ifdef CBK_TEST_GLUE
	glueTests();
#endif
	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
