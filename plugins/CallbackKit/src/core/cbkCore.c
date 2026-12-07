/* cbkCore.c -- the callback kit's core (cbkCore.h, cbk.h): the table of
 * live operations, their packed ids (SPEC 5.3), the request numbering
 * (DC-34), the answer buffer, the clock of cbk_image_us and the thread
 * check of cbk_call (R-K8).  No VM header: the request objects are made by
 * the glue's hook (cbkGlue.c), called by cbk_call on the operation's stack.
 * Compiled everywhere; without a stack switch (CBK_CORO_SUPPORTED 0:
 * Emscripten, 32-bit) every open answers CBK_UNAVAILABLE.
 *
 * The table: CBK_MAX_OPS slots, a slot's generation counted up at each
 * open, and a FIFO of the free slots, so that the slot of a closed
 * operation is reused as late as possible.  An id packs the tag bit 56,
 * the nonce of this setup (16 bits, drawn from the glue's seed), the
 * slot's generation (20 bits) and the slot (20 bits): an id saved in an
 * image and brought back in another session names no live operation
 * (another nonce), nor does a stale id of this session (another
 * generation).
 *
 * Stacks: one per live operation, of its kind's size; a finished operation
 * gives its stack back at once, kept (CBK_STACK_CACHE, of any size: a
 * stack of the wrong size is not reused) or unmapped.  Nothing here is
 * thread-safe: the VM thread drives every operation of a copy; only
 * cbk_call's thread check may run on another thread, and it reads one
 * field of the operation. */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
# include <windows.h>
#else
# include <pthread.h>
#endif

#include "cbkCore.h"
#include "../coro/cbkCoroSwitch.h"

/* The states of an operation */
enum { FRESH = 0, RUNNING, PENDING, FINISHED };

#if defined(_WIN32)
typedef DWORD cbk_thread;
static cbk_thread currentThread(void) { return GetCurrentThreadId(); }
static int sameThread(cbk_thread a, cbk_thread b) { return a == b; }
#else
typedef pthread_t cbk_thread;
static cbk_thread currentThread(void) { return pthread_self(); }
static int sameThread(cbk_thread a, cbk_thread b) { return pthread_equal(a, b) != 0; }
#endif

struct cbk_op {
	int64_t id;
	int slot;
	int state;
	const cbk_kind_config *kind;
	uint64_t handle;
	cbk_body body;
	void *state_;			/* kind->stateSize bytes (at least one) */
	cbk_thread thread;		/* the thread that opened it */
	int aborting;
	int failCode;			/* a primitive failure the glue reports at the end */
	size_t needBytes;		/* PrimErrNoMemory: the bytes the image should make room for */
	int undelivered;		/* the pending request's objects are not made: why */
	int timed;			/* imageUs is counted */
	int result;			/* the body's answer, once FINISHED */
	uint64_t seq;			/* the number of the pending (or last) request */
	uint64_t epoch;			/* callbacks answered */
	int64_t imageUs;		/* time in the image (timed kinds) */
	int64_t outAt;			/* the clock at the last switch out */
	uint64_t lifoGroup;		/* cbk_set_lifo_group: 0 none */
	uint64_t openOrder;		/* opens of this copy before it, plus one */
	/* the pending request (args on the body's stack, valid while it waits) */
	int32_t tag;
	const cbk_value *args;
	int nargs;
	uint32_t accept;
	/* the answer */
	int answerStatus;
	cbk_value answer;
	unsigned char *buffer;		/* the answer's bytes */
	size_t bufferSize;
#if CBK_CORO_SUPPORTED
	cbk_stack *stack;
#endif
};

static cbk_op *slots[CBK_MAX_OPS];
static uint32_t generations[CBK_MAX_OPS];
static int freeRing[CBK_MAX_OPS];	/* the free slots, oldest first */
static int freeHead, freeCount = -1;	/* -1: not filled yet */
static int liveCount;
static uint64_t nonce;
static int backend = -1;		/* -1: not set up */
static uint64_t requestNumbers;		/* the last request number of this copy */
static uint64_t totalCalls, totalAborts;
static uint64_t opens;			/* operations opened by this copy */
static cbk_request_hook requestHook;
static cbk_op *running;			/* the operation whose stack runs now */
#if CBK_CORO_SUPPORTED
static cbk_stack *cache[CBK_STACK_CACHE];
static int cached;
#endif


/*** Setup ***/

static void
fillFreeRing(void)
{
	int k;

	if (freeCount >= 0) {
		return;
	}
	for (k = 0; k < CBK_MAX_OPS; k++) {
		freeRing[k] = k;
	}
	freeHead = 0;
	freeCount = CBK_MAX_OPS;
}

int
cbk_core_setup(uint64_t seed, const char *override)
{
	/* splitmix64's finalizer: every bit of the seed counts */
	uint64_t z = seed + 0x9E3779B97F4A7C15ull;

	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	z ^= z >> 31;
	if (backend >= 0 && (z & 0xFFFF) == nonce) {
		z ^= 0x5A5A;	/* a new setup never keeps the nonce */
	}
	nonce = z & 0xFFFF;
	fillFreeRing();
#if CBK_CORO_SUPPORTED
	backend = cbk_stack_setup(0) ? CBK_BACKEND_COROUTINE : CBK_BACKEND_NONE;
#else
	backend = CBK_BACKEND_NONE;
#endif
	if (override != NULL && strcmp(override, "none") == 0) {
		backend = CBK_BACKEND_NONE;
	}
	return backend;
}

int
cbk_core_backend(void)
{
	return backend > 0 ? backend : CBK_BACKEND_NONE;
}

const char *
cbk_core_backend_name(void)
{
	return cbk_core_backend() == CBK_BACKEND_COROUTINE ? "coroutine" : "none";
}

const char *
cbk_core_switch_name(void)
{
#if CBK_CORO_SUPPORTED
	return cbk_stack_impl();
#else
	return "none";
#endif
}

void
cbk_core_set_request_hook(cbk_request_hook hook)
{
	requestHook = hook;
}


/*** The clock ***/

int64_t
cbk_core_now_us(void)
{
#if defined(_WIN32)
	static LARGE_INTEGER frequency;
	LARGE_INTEGER now;

	if (frequency.QuadPart == 0) {
		QueryPerformanceFrequency(&frequency);
	}
	QueryPerformanceCounter(&now);
	return (int64_t)(now.QuadPart / frequency.QuadPart * 1000000
		+ now.QuadPart % frequency.QuadPart * 1000000 / frequency.QuadPart);
#else
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
#endif
}


/*** Stacks ***/

#if CBK_CORO_SUPPORTED

/* The loop of every stack: one operation per start */
static void
opMain(cbk_stack *s)
{
	cbk_op *op = s->job;

	op->result = op->body(op, op->state_);
	op->state = FINISHED;
	s->job = NULL;
}

static cbk_stack *
takeStack(size_t size)
{
	int k;

	size = cbk_stack_rounded(size);	/* (the backend's size: page-rounded, agy u6 A16) */
	for (k = cached - 1; k >= 0; k--) {
		if (cache[k]->size >= size && cache[k]->size - size < 4096) {
			cbk_stack *s = cache[k];

			cache[k] = cache[--cached];
			return s;
		}
	}
	return cbk_stack_new(size, opMain);
}

static void
giveStack(cbk_stack *s)
{
	if (cached < CBK_STACK_CACHE) {
		cache[cached++] = s;
	} else {
		cbk_stack_delete(s);
	}
}

#endif


/*** Operations ***/

static int64_t
packId(int slot)
{
	return (int64_t)(CBK_ID_TAG | (nonce << 40) | ((uint64_t)(generations[slot] & 0xFFFFF) << 20)
		| (uint64_t)slot);
}

cbk_op *
cbk_core_open(const cbk_kind_config *k, uint64_t handle, cbk_body body, const void *state, int *status)
{
	cbk_op *op;
	int slot;

	if (cbk_core_backend() != CBK_BACKEND_COROUTINE || k == NULL || body == NULL) {
		*status = CBK_UNAVAILABLE;
		return NULL;
	}
	fillFreeRing();
	if (liveCount >= CBK_MAX_OPS || freeCount <= 0) {
		*status = CBK_TOO_DEEP;
		return NULL;
	}
#if CBK_CORO_SUPPORTED
	if (!cbk_stack_setup(1)) {	/* Windows: the thread becomes a fiber now */
		*status = CBK_UNAVAILABLE;
		return NULL;
	}
#endif
	op = calloc(1, sizeof *op);
	if (op == NULL || (op->state_ = calloc(1, k->stateSize ? k->stateSize : 1)) == NULL) {
		free(op);
		*status = CBK_NO_MEMORY;
		return NULL;
	}
#if CBK_CORO_SUPPORTED
	if ((op->stack = takeStack(k->stackSize)) == NULL) {
		free(op->state_);
		free(op);
		*status = CBK_NO_MEMORY;
		return NULL;
	}
#endif
	if (state != NULL && k->stateSize) {
		memcpy(op->state_, state, k->stateSize);
	}
	slot = freeRing[freeHead];
	freeHead = (freeHead + 1) % CBK_MAX_OPS;
	freeCount--;
	generations[slot]++;
	slots[slot] = op;
	liveCount++;
	op->slot = slot;
	op->id = packId(slot);
	op->kind = k;
	op->handle = handle;
	op->body = body;
	op->thread = currentThread();
	op->timed = k->timed != 0;
	op->openOrder = ++opens;
	op->state = FRESH;
	*status = CBK_OK;
	return op;
}

cbk_op *
cbk_core_lookup(int64_t id)
{
	uint64_t u = (uint64_t)id;
	uint32_t slot = (uint32_t)(u & 0xFFFFF);
	cbk_op *op;

	if ((u >> 56) != 1 || ((u >> 40) & 0xFFFF) != nonce || slot >= CBK_MAX_OPS) {
		return NULL;
	}
	op = slots[slot];
	return op != NULL && op->id == id ? op : NULL;
}

int64_t
cbk_core_id(const cbk_op *op)
{
	return op->id;
}

const cbk_kind_config *
cbk_core_kind(const cbk_op *op)
{
	return op->kind;
}

static void
release(cbk_op *op)
{
	slots[op->slot] = NULL;
	freeRing[(freeHead + freeCount) % CBK_MAX_OPS] = op->slot;
	freeCount++;
	liveCount--;
#if CBK_CORO_SUPPORTED
	if (op->stack) {
		giveStack(op->stack);
	}
#endif
	free(op->buffer);
	free(op->state_);
	free(op);
}

int
cbk_core_resume(cbk_op *op)
{
	cbk_op *outer;

	switch (op->state) {
	case FINISHED:
		return CBK_CORE_DONE;
	case FRESH:
#if CBK_CORO_SUPPORTED
		op->stack->job = op;
#endif
		break;
	case PENDING:
		if (op->timed) {
			op->imageUs += cbk_core_now_us() - op->outAt;
		}
		break;
	default:	/* RUNNING: resumed from its own stack, which no body does */
		cbk_core_abort(op, 0);
		return CBK_CORE_PENDING;
	}
	op->state = RUNNING;
	outer = running;
	running = op;
#if CBK_CORO_SUPPORTED
	cbk_stack_resume(op->stack);
#endif
	running = outer;
	if (op->state == PENDING) {
		return CBK_CORE_PENDING;
	}
#if CBK_CORO_SUPPORTED
	/* finished: its stack goes back at once */
	giveStack(op->stack);
	op->stack = NULL;
#endif
	if (op->aborting) {
		totalAborts++;
	}
	return CBK_CORE_DONE;
}

int
cbk_core_pending(const cbk_op *op)
{
	return op->state == PENDING;
}

int
cbk_core_pending_request(const cbk_op *op, const cbk_kind_config *k, uint64_t handle, uint64_t *seq,
                         uint32_t *accept, int *undelivered)
{
	if (op->state != PENDING || op->kind != k || op->handle != handle) {
		return 0;
	}
	*seq = op->seq;
	*accept = op->accept;
	*undelivered = op->undelivered;
	return 1;
}

int
cbk_core_finished(const cbk_op *op)
{
	return op->state == FINISHED;
}

uint64_t
cbk_core_seq(const cbk_op *op)
{
	return op->seq;
}

int32_t
cbk_core_request(const cbk_op *op, const cbk_value **args, int *nargs, uint32_t *accept)
{
	if (args) {
		*args = op->args;
	}
	if (nargs) {
		*nargs = op->nargs;
	}
	if (accept) {
		*accept = op->accept;
	}
	return op->tag;
}

void *
cbk_core_answer_buffer(cbk_op *op, size_t bytes)
{
	if (bytes > op->bufferSize || op->buffer == NULL) {
		size_t size = bytes > 64 ? bytes : 64;
		unsigned char *b = realloc(op->buffer, size);

		if (b == NULL) {
			return NULL;
		}
		op->buffer = b;
		op->bufferSize = size;
	}
	return op->buffer;
}

static size_t
unitBytes(cbk_kind kind)
{
	switch (kind) {
	case CBK_UCS4: return 4;
	case CBK_INTS: return 8;
	default: return 1;
	}
}

int
cbk_core_answer(cbk_op *op, int status, const cbk_value *answer)
{
	if (status == CBK_OK && answer != NULL) {
		cbk_value a = *answer;

		switch (a.kind) {
		case CBK_UTF8: case CBK_LATIN1: case CBK_UCS4: case CBK_BYTES: case CBK_INTS: {
			size_t bytes = a.u.s.n * unitBytes(a.kind);

			if (a.u.s.p != op->buffer || bytes > op->bufferSize) {
				void *b = cbk_core_answer_buffer(op, bytes);

				if (b == NULL) {
					return CBK_NO_MEMORY;
				}
				if (bytes) {
					memmove(b, a.u.s.p, bytes);
				}
				a.u.s.p = b;
			}
			if (bytes == 0) {
				a.u.s.p = op->buffer;
			}
			break;
		}
		default:
			break;
		}
		op->answer = a;
	} else {
		memset(&op->answer, 0, sizeof op->answer);
	}
	op->answerStatus = status;
	return 0;
}

void
cbk_core_abort(cbk_op *op, int failCode)
{
	op->aborting = 1;
	if (failCode && !op->failCode) {
		op->failCode = failCode;
	}
}

int
cbk_core_undelivered(const cbk_op *op)
{
	return op->state == PENDING ? op->undelivered : 0;
}

void
cbk_core_delivered(cbk_op *op)
{
	op->undelivered = 0;
}

int
cbk_core_fail_code(const cbk_op *op)
{
	return op->failCode;
}

void
cbk_core_need_bytes(cbk_op *op, size_t bytes)
{
	if (bytes > op->needBytes) {
		op->needBytes = bytes;
	}
}

size_t
cbk_core_needed_bytes(const cbk_op *op)
{
	return op->needBytes;
}

int
cbk_core_result(const cbk_op *op)
{
	return op->result;
}

void
cbk_core_free(cbk_op *op)
{
	if (op != NULL && (op->state == FINISHED || op->state == FRESH)) {
		release(op);
	}
}

int
cbk_core_close(cbk_op *op)
{
	int result;

	if (op->state != FINISHED && op->state != FRESH) {
		cbk_core_abort(op, 0);
		while (op->state == PENDING) {
			op->answerStatus = CBK_ABORT;
			cbk_core_resume(op);
		}
	}
	result = op->state == FINISHED ? op->result : 0;
	release(op);
	return result;
}

int
cbk_core_lifo_blocked(const cbk_op *op)
{
	int k;

	if (op->lifoGroup == 0 || liveCount <= 1) {
		return 0;	/* (the common case of every resume: op alone) */
	}
	for (k = 0; k < CBK_MAX_OPS; k++) {
		if (slots[k] != NULL && slots[k] != op && slots[k]->lifoGroup == op->lifoGroup
		    && slots[k]->openOrder > op->openOrder) {
			return 1;
		}
	}
	return 0;
}

int
cbk_core_live(void)
{
	return liveCount;
}

int
cbk_core_handle_busy(uint64_t handle)
{
	int k;

	if (liveCount == 0) {
		return 0;
	}
	for (k = 0; k < CBK_MAX_OPS; k++) {
		if (slots[k] != NULL && slots[k]->handle == handle) {
			return 1;
		}
	}
	return 0;
}

void
cbk_core_stats(uint64_t *calls, uint64_t *aborts)
{
	*calls = totalCalls;
	*aborts = totalAborts;
}

int
cbk_core_shutdown(void)
{
	if (liveCount > 0) {
		return 0;
	}
#if CBK_CORO_SUPPORTED
	while (cached > 0) {
		cbk_stack_delete(cache[--cached]);
	}
#endif
	return 1;
}

cbk_op *
cbk_core_running(void)
{
	return running;
}

int
cbk_core_on_kit_stack(void)
{
#if CBK_CORO_SUPPORTED
	/* (the frame's address, not a local's: AddressSanitizer may keep locals
	   on a fake stack of its own) */
	return running != NULL && running->stack != NULL && cbk_stack_contains(running->stack, __builtin_frame_address(0));
#else
	return 0;
#endif
}

size_t
cbk_core_stack_used(const cbk_op *op)
{
#if CBK_CORO_SUPPORTED
	return op->stack ? cbk_stack_used(op->stack) : 0;
#else
	(void)op;
	return 0;
#endif
}

size_t
cbk_core_stack_high_water(void)
{
	size_t most = 0;
#if CBK_CORO_SUPPORTED
	size_t used;
	int k;

	for (k = 0; k < cached; k++) {
		used = cbk_stack_used(cache[k]);
		most = used > most ? used : most;
	}
	for (k = 0; k < CBK_MAX_OPS; k++) {
		if (slots[k] != NULL && slots[k]->stack != NULL) {
			used = cbk_stack_used(slots[k]->stack);
			most = used > most ? used : most;
		}
	}
#endif
	return most;
}


/*** The engine side (cbk.h) ***/

int
cbk_call(cbk_op *op, int32_t tag, const cbk_value *args, int nargs, uint32_t accept, cbk_value *answer)
{
	int failCode;

	if (op == NULL) {
		return CBK_ABORT;
	}
	if (!sameThread(op->thread, currentThread())) {
		return CBK_WRONG_THREAD;	/* the op is not touched */
	}
	if (op->aborting) {
		return CBK_ABORT;
	}
	if (op->state != RUNNING || op != running || nargs < 0 || nargs > CBK_MAX_ARGS
	    || (nargs > 0 && args == NULL)) {
		cbk_core_abort(op, 0);
		return CBK_ABORT;
	}
#if CBK_CORO_SUPPORTED
	op->seq = ++requestNumbers;
	op->tag = tag;
	op->args = args;
	op->nargs = nargs;
	op->accept = accept;
	op->answerStatus = CBK_ABORT;
	op->undelivered = 0;
	failCode = 0;
	if (requestHook != NULL && (failCode = requestHook(op)) > 0) {
		/* the request objects cannot be made (R-K3) */
		cbk_core_abort(op, failCode);
		op->args = NULL;
		return CBK_ABORT;
	}
	if (failCode < 0) {
		/* not now (object memory is full): the glue makes them again on
		   the VM's stack once the image collected or grew memory */
		op->undelivered = -failCode;
	}
	op->state = PENDING;
	if (op->timed) {
		op->outAt = cbk_core_now_us();
	}
	cbk_stack_yield(op->stack);
	/* resumed: running again (cbk_core_resume set the state) */
	op->args = NULL;
	if (op->aborting || op->answerStatus == CBK_ABORT) {
		op->aborting = 1;
		return CBK_ABORT;
	}
	if (op->answerStatus != CBK_OK) {
		op->aborting = 1;
		return op->answerStatus;
	}
	op->epoch++;
	totalCalls++;
	if (answer != NULL) {
		*answer = op->answer;
	}
	return CBK_OK;
#else
	(void)tag; (void)accept; (void)answer; (void)failCode; (void)requestNumbers; (void)requestHook;
	cbk_core_abort(op, 0);
	return CBK_ABORT;
#endif
}

int
cbk_aborting(const cbk_op *op)
{
	return op->aborting;
}

uint64_t
cbk_epoch(const cbk_op *op)
{
	return op->epoch;
}

int64_t
cbk_image_us(const cbk_op *op)
{
	return op->imageUs;
}

void
cbk_set_timed(cbk_op *op, int timed)
{
	op->timed = timed != 0;
}

void *
cbk_state(cbk_op *op)
{
	return op->state_;
}

uint64_t
cbk_handle(const cbk_op *op)
{
	return op->handle;
}

void
cbk_set_lifo_group(cbk_op *op, uint64_t group)
{
	op->lifoGroup = group;
}
