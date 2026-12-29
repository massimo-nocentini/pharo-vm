/* asyncTest.c -- tests of src/common/sqAsyncJobs.c (include/pharovm/asyncJobs.h)
 *
 * Linked with sqAsyncJobs.c alone: signalSemaphoreWithIndex is the stub
 * below, which counts the signals of each index and wakes the waiters.  The
 * calling thread is the VM thread.  run-c-tests.sh builds and runs it in its
 * lanes:
 *
 *   asyncTest [unit]            every case (those that need threads only
 *                               when ASYNC_THREADS is 1, the wrong-thread
 *                               case only with NDEBUG)
 *   asyncTest unit CASE...      the named cases
 *   asyncTest soak SECONDS      8 submitter loops on the VM thread against
 *                               4 workers, random kinds, lanes, cancels and
 *                               discards, while another thread calls the
 *                               any-thread functions (lane tsan)
 *   asyncTest stress ROUNDS     owner shutdown with 64 running and 1000
 *                               queued jobs, ROUNDS times: never longer than
 *                               one step plus 5 ms per turn of the 64 workers
 *                               on the CPUs, every state released
 *   asyncTest fork              fork() while jobs run: the child sees them
 *                               FAILED with ASYNC_E_NORUNNER and runs new ones
 *   asyncTest signals           a storm of process-directed signals while
 *                               jobs run: every one handled on the VM thread
 *                               (Linux)
 *
 * Prints one line per case and exits 0, or prints the failed check and exits 1.
 */

#if defined(__linux__) && !defined(_GNU_SOURCE)
# define _GNU_SOURCE
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "pharovm/asyncJobs.h"

#ifndef ASYNC_THREADS
# ifdef __EMSCRIPTEN__
#  define ASYNC_THREADS 0
# else
#  define ASYNC_THREADS 1
# endif
#endif

#if ASYNC_THREADS
# include <pthread.h>
# include <signal.h>
# include <unistd.h>
# include <errno.h>
# include <sys/types.h>
# include <sys/wait.h>
# ifdef __linux__
#  include <dirent.h>
#  include <sys/syscall.h>
# endif
#endif

#define SEMAPHORE 3

static int failures;
static const char *currentCase = "";

/* The wall-clock bounds of the cases are multiplied by ASYNC_TEST_TIME_SCALE
 * (an integer, 1 when unset): a slow, shared CI runner (macos-15-intel) sets
 * it, so that the bounds still prove a cancel or a deadline is honoured
 * there, with room for its turns on the CPUs. */
static int64_t timeScale = 1;

static int64_t
slack(int64_t ns)
{
	return ns * timeScale;
}

#define CHECK(cond) do { if (!(cond)) { \
	fprintf(stderr, "asyncTest: %s: %s:%d: CHECK(%s) failed\n", currentCase, __FILE__, __LINE__, #cond); \
	fflush(stderr); exit(1); } } while (0)
#define CHECK_EQ(a, b) do { int64_t a_ = (int64_t)(a), b_ = (int64_t)(b); if (a_ != b_) { \
	fprintf(stderr, "asyncTest: %s: %s:%d: %s = %lld, expected %s = %lld\n", currentCase, __FILE__, __LINE__, \
		#a, (long long)a_, #b, (long long)b_); fflush(stderr); exit(1); } } while (0)


/*** The VM side: the stub of signalSemaphoreWithIndex ***/

static volatile long signalCount;	/* signals of SEMAPHORE */
static volatile long otherSignals;
#if ASYNC_THREADS
static pthread_mutex_t signalLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t signalled = PTHREAD_COND_INITIALIZER;
#endif

intptr_t
signalSemaphoreWithIndex(intptr_t index)
{
#if ASYNC_THREADS
	pthread_mutex_lock(&signalLock);
#endif
	if (index == SEMAPHORE)
		signalCount += 1;
	else
		otherSignals += 1;
#if ASYNC_THREADS
	pthread_cond_broadcast(&signalled);
	pthread_mutex_unlock(&signalLock);
#endif
	return 1;
}

static long
signals(void)
{
	long n;
#if ASYNC_THREADS
	pthread_mutex_lock(&signalLock);
#endif
	n = signalCount;
#if ASYNC_THREADS
	pthread_mutex_unlock(&signalLock);
#endif
	return n;
}

static int64_t
nowNs(void)
{
	return async_now_ns();
}

/* Waits up to timeoutMs for a signal of SEMAPHORE after the count before and
 * answers the count.  A worker signals after it unlocks the pool, so a
 * collect() can drain its record and return before that signal: the signal
 * is due, not done. */
static long
signalsAbove(long before, int timeoutMs)
{
#if ASYNC_THREADS
	struct timespec ts;
	long n;

	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += timeoutMs / 1000;
	ts.tv_nsec += (long)(timeoutMs % 1000) * 1000000;
	if (ts.tv_nsec >= 1000000000) {
		ts.tv_sec += 1;
		ts.tv_nsec -= 1000000000;
	}
	pthread_mutex_lock(&signalLock);
	while (signalCount <= before)
		if (pthread_cond_timedwait(&signalled, &signalLock, &ts) != 0)
			break;
	n = signalCount;
	pthread_mutex_unlock(&signalLock);
	return n;
#else
	(void)timeoutMs;
	return signals() > before ? signals() : before;
#endif
}

static void
sleepUs(long us)
{
#if ASYNC_THREADS
	struct timespec ts = { us / 1000000, (us % 1000000) * 1000 };

	while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
		;
#else
	int64_t until = nowNs() + (int64_t)us * 1000;

	while (nowNs() < until)
		;
#endif
}


/*** Kinds ***/

enum { K_NOOP, K_COUNT, K_FAIL, K_SPIN, K_GATE, K_LANE, K_PROBE, K_HOLD };

typedef struct Lane Lane;
typedef struct {
	int kind;
	int steps;				/* K_COUNT, K_SPIN, K_LANE: the steps to make */
	int made;
	int code;				/* K_FAIL */
	int64_t spinNs;			/* K_SPIN, K_LANE: per step */
	int sequence;			/* K_LANE: the place in its lane */
	Lane *lane;
	int64_t lastStart;		/* K_SPIN: when the last step began */
	int64_t lastDeadline;
	int lateStarts;			/* K_SPIN: steps begun after their deadline (+ tolerance) */
	volatile int started;
	int released;
	/* K_PROBE: what the step saw on its thread */
	int stackOk, maskOk;
	/* K_HOLD: answers DONE once open (its own gate); the worker of its last step */
	volatile int open;
	volatile int worker;
} State;

struct Lane {
	volatile int inside;	/* steps of the lane running now */
	int overlaps;
	int next;				/* the sequence expected next */
	int outOfOrder;
#if ASYNC_THREADS
	pthread_mutex_t mutex;
#endif
};

static volatile int gateOpen;
static volatile long releases;
static volatile long liveStates;

static State *
newState(int kind)
{
	State *s = calloc(1, sizeof *s);

	CHECK(s != NULL);
	s->kind = kind;
	__atomic_add_fetch(&liveStates, 1, __ATOMIC_RELAXED);
	return s;
}

static void
spinFor(int64_t ns, const AsyncStepContext *ctx, int honourDeadline)
{
	int64_t until = nowNs() + ns;
	volatile uint64_t x = 0;

	for (;;) {
		int64_t now = nowNs();

		if (now >= until || async_cancelled(ctx) || (honourDeadline && now >= ctx->deadlineNs))
			return;
		for (int i = 0; i < 100; i++)
			x += i;
	}
}

static int
testStep(void *data, const AsyncStepContext *ctx)
{
	State *s = data;

	__atomic_store_n(&s->started, 1, __ATOMIC_RELEASE);
	switch (s->kind) {
	case K_NOOP:
		return ASYNC_STEP_DONE;
	case K_COUNT:
		s->made += 1;
		async_set_progress(ctx, s->made * 10);
		return s->made >= s->steps ? ASYNC_STEP_DONE : ASYNC_STEP_MORE;
	case K_FAIL:
		return -s->code;
	case K_SPIN: {
		int64_t start = nowNs();

		/* a step that began after its deadline (the slice runner's
		 * contract: none does; 200 us of tolerance for the clock calls) */
		if (ctx->worker < 0 && start > ctx->deadlineNs + slack(200000))
			s->lateStarts += 1;
		s->lastStart = start;
		s->lastDeadline = ctx->deadlineNs;
		spinFor(s->spinNs, ctx, 0);
		s->made += 1;
		async_set_progress(ctx, s->made);
		if (async_cancelled(ctx))
			return ASYNC_STEP_MORE;
		return s->steps > 0 && s->made >= s->steps ? ASYNC_STEP_DONE : ASYNC_STEP_MORE;
	}
	case K_GATE:
		while (!__atomic_load_n(&gateOpen, __ATOMIC_ACQUIRE) && !async_cancelled(ctx)) {
			if (ctx->worker < 0)
				return ASYNC_STEP_MORE;
			sleepUs(50);
		}
		return async_cancelled(ctx) && !__atomic_load_n(&gateOpen, __ATOMIC_ACQUIRE) ? ASYNC_STEP_MORE : ASYNC_STEP_DONE;
	case K_LANE: {
		Lane *lane = s->lane;
		int inside = __atomic_add_fetch(&lane->inside, 1, __ATOMIC_ACQ_REL);

		if (inside != 1)
			lane->overlaps += 1;
		if (s->made == 0) {
#if ASYNC_THREADS
			pthread_mutex_lock(&lane->mutex);
#endif
			if (s->sequence != lane->next)
				lane->outOfOrder += 1;
			lane->next = s->sequence + 1;
#if ASYNC_THREADS
			pthread_mutex_unlock(&lane->mutex);
#endif
		}
		spinFor(s->spinNs, ctx, 0);
		s->made += 1;
		__atomic_sub_fetch(&lane->inside, 1, __ATOMIC_ACQ_REL);
		return s->made >= s->steps ? ASYNC_STEP_DONE : ASYNC_STEP_MORE;
	}
	case K_HOLD:
		__atomic_store_n(&s->worker, ctx->worker, __ATOMIC_RELEASE);
		if (__atomic_load_n(&s->open, __ATOMIC_ACQUIRE) || async_cancelled(ctx))
			return ASYNC_STEP_DONE;
		if (ctx->worker >= 0)
			sleepUs(50);
		return ASYNC_STEP_MORE;
	case K_PROBE: {
#if ASYNC_THREADS && defined(__linux__)
		pthread_attr_t attributes;
		size_t size = 0;
		sigset_t mask;

		if (pthread_getattr_np(pthread_self(), &attributes) == 0) {
			pthread_attr_getstacksize(&attributes, &size);
			pthread_attr_destroy(&attributes);
		}
		s->stackOk = size >= ((size_t)4 << 20);
		pthread_sigmask(SIG_BLOCK, NULL, &mask);
		s->maskOk = sigismember(&mask, SIGUSR1) && sigismember(&mask, SIGIO) && sigismember(&mask, SIGCHLD)
			&& sigismember(&mask, SIGALRM) && sigismember(&mask, SIGINT) && sigismember(&mask, SIGTERM)
			&& !sigismember(&mask, SIGSEGV) && !sigismember(&mask, SIGBUS) && !sigismember(&mask, SIGFPE);
#endif
		return ASYNC_STEP_DONE;
	}
	}
	return -99;
}

static void
testRelease(void *data)
{
	State *s = data;

	CHECK(s->released == 0);
	s->released = 1;
	__atomic_add_fetch(&releases, 1, __ATOMIC_RELAXED);
	__atomic_sub_fetch(&liveStates, 1, __ATOMIC_RELAXED);
	free(s);
}

static const AsyncJobKind testKind = { "test", testStep, testRelease };


/*** Helpers ***/

typedef struct {
	int64_t key, state, value;
} Rec;

static int64_t nextKey = 1000;

static int64_t
submit(AsyncOwner *owner, State *s, int64_t lane, int64_t *key)
{
	int64_t k = nextKey++;
	int64_t id = async_submit(owner, &testKind, s, k, lane);

	if (key)
		*key = k;
	return id;
}

static int
drain(Rec *out, int max)
{
	int64_t triples[3 * 64];
	int got = 0;

	while (got < max) {
		int want = max - got < 64 ? max - got : 64;
		int n = async_next_finished(triples, want);

		for (int i = 0; i < n; i++) {
			out[got + i].key = triples[3 * i];
			out[got + i].state = triples[3 * i + 1];
			out[got + i].value = triples[3 * i + 2];
		}
		got += n;
		if (n < want)
			break;
	}
	return got;
}

/* Collects n records within timeoutMs (in slices when the pool has no thread) */
static int
collect(Rec *out, int n, int timeoutMs)
{
	int64_t deadline = nowNs() + (int64_t)timeoutMs * 1000000;
	int got = 0;
	int64_t info[ASYNC_INFO_SLOTS];

	for (;;) {
#if ASYNC_THREADS
		long before = signals();
#endif

		got += drain(out + got, n - got);
		if (got >= n || nowNs() > deadline)
			return got;
		async_info(info, ASYNC_INFO_SLOTS);
		if (info[ASYNC_INFO_THREADS] == 0) {
			async_run_slice(1000000);
			continue;
		}
#if ASYNC_THREADS
		{
			struct timespec ts;

			clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_nsec += 2000000;
			if (ts.tv_nsec >= 1000000000) {
				ts.tv_sec += 1;
				ts.tv_nsec -= 1000000000;
			}
			pthread_mutex_lock(&signalLock);
			while (signalCount == before)
				if (pthread_cond_timedwait(&signalled, &signalLock, &ts) != 0)
					break;
			pthread_mutex_unlock(&signalLock);
		}
#endif
	}
}

static Rec *
findKey(Rec *recs, int n, int64_t key)
{
	for (int i = 0; i < n; i++)
		if (recs[i].key == key)
			return &recs[i];
	return NULL;
}

static int64_t
infoSlot(int slot)
{
	int64_t info[ASYNC_INFO_SLOTS];

	CHECK_EQ(async_info(info, ASYNC_INFO_SLOTS), ASYNC_INFO_SLOTS);
	return info[slot];
}

#if ASYNC_THREADS
static void
waitStarted(State *s)
{
	int64_t deadline = nowNs() + 5000000000LL;

	while (!__atomic_load_n(&s->started, __ATOMIC_ACQUIRE)) {
		CHECK(nowNs() < deadline);
		sleepUs(50);
	}
}
#endif

/* Every case ends with nothing queued, running or finished-not-discarded,
 * an empty ring, and every state released */
static void
endCase(void)
{
	Rec rec;

	CHECK_EQ(drain(&rec, 1), 0);
	CHECK_EQ(infoSlot(ASYNC_INFO_QUEUED), 0);
	CHECK_EQ(infoSlot(ASYNC_INFO_RUNNING), 0);
	CHECK_EQ(infoSlot(ASYNC_INFO_FINISHED), 0);
	CHECK_EQ(liveStates, 0);
	CHECK(!async_pending());
	printf("ok %s\n", currentCase);
	fflush(stdout);
}

static void
threads(int n)
{
	CHECK_EQ(async_configure(n, SEMAPHORE), ASYNC_THREADS ? n : 0);
}


/*** Cases ***/

static void
caseProtocol(void)
{
	int64_t a = async_now_ns(), b = async_now_ns();
	AsyncOwner *owner;
	int64_t info[ASYNC_INFO_SLOTS + 2];

	CHECK_EQ(async_protocol(), ASYNC_PROTOCOL);
	CHECK_EQ(ASYNC_PROTOCOL, 1);
	CHECK(a > 0 && b >= a);
	owner = async_owner_new("test");
	CHECK(owner != NULL);
	CHECK_EQ(async_info(info, ASYNC_INFO_SLOTS + 2), ASYNC_INFO_SLOTS);
	CHECK_EQ(async_info(info, 3), 3);
	CHECK_EQ(async_info(info, 0), 0);
	CHECK_EQ(infoSlot(ASYNC_INFO_PROTOCOL), 1);
	CHECK(infoSlot(ASYNC_INFO_CPUS) >= 1);
#ifdef __EMSCRIPTEN__
	CHECK_EQ(infoSlot(ASYNC_INFO_MODE), ASYNC_MODE_WASM);
	CHECK_EQ(infoSlot(ASYNC_INFO_THREADS), 0);
	CHECK_EQ(infoSlot(ASYNC_INFO_MAX_THREADS), 0);
#elif ASYNC_THREADS
	CHECK_EQ(infoSlot(ASYNC_INFO_MAX_THREADS), 64);
	{
		int64_t cpus = infoSlot(ASYNC_INFO_CPUS);

		/* the default: min(4, CPUs), before any configure */
		CHECK_EQ(infoSlot(ASYNC_INFO_THREADS), cpus < 4 ? cpus : 4);
		CHECK_EQ(infoSlot(ASYNC_INFO_MODE), ASYNC_MODE_THREADS);
	}
#endif
	/* configure: -1 keeps, bad values refused */
	CHECK_EQ(async_configure(-1, -1), infoSlot(ASYNC_INFO_THREADS));
	CHECK_EQ(async_configure(65, -1), -1);
	CHECK_EQ(async_configure(-2, -1), -1);
	CHECK_EQ(async_configure(-1, -2), -1);
	threads(0);
	CHECK_EQ(infoSlot(ASYNC_INFO_SEMAPHORE), SEMAPHORE);
#ifndef __EMSCRIPTEN__
	CHECK_EQ(infoSlot(ASYNC_INFO_MODE), ASYNC_MODE_SLICES);
#endif
	threads(2);
	CHECK_EQ(infoSlot(ASYNC_INFO_THREADS), ASYNC_THREADS ? 2 : 0);
	/* bad arguments */
	CHECK_EQ(async_submit(NULL, &testKind, NULL, 1, 0), ASYNC_E_ARGUMENT);
	CHECK_EQ(async_submit(owner, NULL, NULL, 1, 0), ASYNC_E_ARGUMENT);
	CHECK_EQ(async_state(0, NULL, NULL), -1);
	CHECK_EQ(async_state(-1, NULL, NULL), -1);
	CHECK_EQ(async_state(12345, NULL, NULL), -1);
	CHECK_EQ(async_cancel(12345), -1);
	CHECK_EQ(async_discard(12345), -1);
	CHECK(async_finished_state(owner, 12345, NULL, NULL) == NULL);
	async_owner_shutdown(owner);
	async_owner_shutdown(NULL);
	endCase();
}

static void
caseRoundTrip(void)
{
	AsyncOwner *owner = async_owner_new("test");
	int64_t key, id, value = -7, progress = -7;
	Rec rec;
	long before = signals();

	threads(4);
	id = submit(owner, newState(K_NOOP), 0, &key);
	CHECK(id > 0);
	CHECK(id & ((int64_t)1 << 56));
	CHECK(id < ((int64_t)1 << 60));		/* a SmallInteger */
	CHECK_EQ(collect(&rec, 1, 5000), 1);
	CHECK_EQ(rec.key, key);
	CHECK_EQ(rec.state, ASYNC_DONE);
	CHECK_EQ(rec.value, 0);
	CHECK(signalsAbove(before, 5000) > before);	/* (its signal may follow the drain) */
	CHECK_EQ(async_state(id, &value, &progress), ASYNC_DONE);
	CHECK_EQ(value, 0);
	CHECK_EQ(progress, 0);
	CHECK_EQ(infoSlot(ASYNC_INFO_FINISHED), 1);
	CHECK_EQ(async_cancel(id), 0);			/* finished */
	CHECK_EQ(releases, 0);
	CHECK_EQ(async_discard(id), 1);
	CHECK_EQ(releases, 1);
	CHECK_EQ(async_state(id, NULL, NULL), -1);	/* stale */
	CHECK_EQ(async_discard(id), -1);
	CHECK_EQ(async_cancel(id), -1);
	/* the same in slices */
	threads(0);
	id = submit(owner, newState(K_NOOP), 0, &key);
	CHECK(id > 0);
	CHECK(async_pending());
	CHECK_EQ(async_state(id, NULL, NULL), ASYNC_QUEUED);
	CHECK_EQ(infoSlot(ASYNC_INFO_QUEUED), 1);
	CHECK_EQ(async_run_slice(10000000), 0);
	CHECK(!async_pending());
	CHECK_EQ(collect(&rec, 1, 1000), 1);
	CHECK_EQ(rec.key, key);
	CHECK_EQ(rec.state, ASYNC_DONE);
	CHECK_EQ(async_discard(id), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

static void
caseProgressAndFailure(void)
{
	AsyncOwner *owner = async_owner_new("test");
	State *count = newState(K_COUNT), *fail = newState(K_FAIL);
	int64_t countKey, failKey, countId, failId, value, progress;
	Rec recs[2];
	int state;

	threads(2);
	count->steps = 5;
	fail->code = 42;
	countId = submit(owner, count, 0, &countKey);
	failId = submit(owner, fail, 0, &failKey);
	CHECK_EQ(collect(recs, 2, 5000), 2);
	CHECK_EQ(findKey(recs, 2, countKey)->state, ASYNC_DONE);
	CHECK_EQ(findKey(recs, 2, countKey)->value, 50);		/* DONE: the last progress count */
	CHECK_EQ(findKey(recs, 2, failKey)->state, ASYNC_FAILED);
	CHECK_EQ(findKey(recs, 2, failKey)->value, -42);
	CHECK_EQ(async_state(countId, &value, &progress), ASYNC_DONE);
	CHECK_EQ(value, 50);
	CHECK_EQ(progress, 50);
	CHECK_EQ(async_state(failId, &value, NULL), ASYNC_FAILED);
	CHECK_EQ(value, -42);
	/* the owner's state of a finished job */
	CHECK(async_finished_state(owner, countId, &state, &value) == count);
	CHECK_EQ(state, ASYNC_DONE);
	CHECK_EQ(count->made, 5);
	CHECK_EQ(async_discard(countId), 1);
	CHECK_EQ(async_discard(failId), 1);
	CHECK(async_finished_state(owner, countId, NULL, NULL) == NULL);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

static void
caseCancelQueued(void)
{
	AsyncOwner *owner = async_owner_new("test");
	int64_t keys[3], ids[3], value = 99;
	Rec recs[3];

	threads(0);
	for (int i = 0; i < 3; i++)
		ids[i] = submit(owner, newState(K_NOOP), 0, &keys[i]);
	CHECK_EQ(async_cancel(ids[1]), 1);
	CHECK_EQ(async_state(ids[1], &value, NULL), ASYNC_CANCELLED);
	CHECK_EQ(value, 0);
	CHECK_EQ(async_cancel(ids[1]), 0);	/* finished already */
	CHECK_EQ(collect(recs, 1, 10), 1);	/* reported at once, without a step */
	CHECK_EQ(recs[0].key, keys[1]);
	CHECK_EQ(recs[0].state, ASYNC_CANCELLED);
	CHECK_EQ(async_run_slice(10000000), 0);
	CHECK_EQ(collect(recs, 2, 1000), 2);
	CHECK_EQ(recs[0].key, keys[0]);
	CHECK_EQ(recs[1].key, keys[2]);
	for (int i = 0; i < 3; i++)
		CHECK_EQ(async_discard(ids[i]), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

#if ASYNC_THREADS
static void
caseCancelRunning(void)
{
	AsyncOwner *owner = async_owner_new("test");
	State *gate = newState(K_GATE), *spin = newState(K_SPIN);
	int64_t gateKey, spinKey, gateId, spinId;
	Rec recs[2];

	threads(2);
	__atomic_store_n(&gateOpen, 0, __ATOMIC_RELEASE);
	spin->spinNs = 1000000;		/* forever, in 1 ms steps */
	gateId = submit(owner, gate, 0, &gateKey);
	spinId = submit(owner, spin, 0, &spinKey);
	waitStarted(gate);
	waitStarted(spin);
	CHECK_EQ(async_state(gateId, NULL, NULL), ASYNC_RUNNING);
	CHECK_EQ(infoSlot(ASYNC_INFO_RUNNING), 2);
	CHECK_EQ(async_cancel(gateId), 1);
	CHECK_EQ(async_cancel(spinId), 1);
	CHECK_EQ(collect(recs, 2, 5000), 2);
	CHECK_EQ(findKey(recs, 2, gateKey)->state, ASYNC_CANCELLED);
	CHECK_EQ(findKey(recs, 2, spinKey)->state, ASYNC_CANCELLED);
	CHECK_EQ(findKey(recs, 2, spinKey)->value, 0);
	CHECK_EQ(async_discard(gateId), 1);
	CHECK_EQ(async_discard(spinId), 1);
	/* a step that finishes DONE although cancel was asked: DONE */
	gate = newState(K_GATE);
	gateId = submit(owner, gate, 0, &gateKey);
	waitStarted(gate);
	__atomic_store_n(&gateOpen, 1, __ATOMIC_RELEASE);
	CHECK_EQ(collect(recs, 1, 5000), 1);
	CHECK_EQ(recs[0].state, ASYNC_DONE);
	CHECK_EQ(async_discard(gateId), 1);
	__atomic_store_n(&gateOpen, 0, __ATOMIC_RELEASE);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

static void
caseDiscardRunning(void)
{
	AsyncOwner *owner = async_owner_new("test");
	State *gate = newState(K_GATE);
	int64_t key, id;
	Rec rec;

	threads(1);
	__atomic_store_n(&gateOpen, 0, __ATOMIC_RELEASE);
	id = submit(owner, gate, 0, &key);
	waitStarted(gate);
	CHECK_EQ(async_discard(id), 1);
	CHECK_EQ(async_state(id, NULL, NULL), -1);	/* gone for the image at once */
	CHECK_EQ(async_discard(id), -1);
	CHECK_EQ(infoSlot(ASYNC_INFO_FINISHED), 0);
	/* it still reports once, then the VM thread releases it */
	CHECK_EQ(collect(&rec, 1, 5000), 1);
	CHECK_EQ(rec.key, key);
	CHECK_EQ(rec.state, ASYNC_CANCELLED);
	CHECK_EQ(releases, 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}
#endif

static void
caseDiscardQueuedAndIds(void)
{
	AsyncOwner *owner = async_owner_new("test");
	int64_t key, id, id2, stale;
	Rec rec;

	threads(0);
	id = submit(owner, newState(K_NOOP), 0, &key);
	CHECK_EQ(async_discard(id), 1);			/* queued: cancelled and released now */
	CHECK_EQ(releases, 1);
	CHECK_EQ(async_state(id, NULL, NULL), -1);
	CHECK_EQ(collect(&rec, 1, 10), 1);
	CHECK_EQ(rec.state, ASYNC_CANCELLED);
	/* the slot comes back; its next id has another generation */
	stale = id;
	id2 = submit(owner, newState(K_NOOP), 0, NULL);
	CHECK(id2 != stale);
	CHECK_EQ(id2 >> 40, stale >> 40);			/* tag and nonce */
	CHECK_EQ(async_state(stale, NULL, NULL), -1);
	CHECK_EQ(async_state(id2, NULL, NULL), ASYNC_QUEUED);
	CHECK_EQ(async_state(id2 ^ ((int64_t)1 << 40), NULL, NULL), -1);	/* another nonce */
	/* ids stale after the owner's shutdown, its jobs CANCELLED with ASYNC_E_CLOSING */
	async_owner_shutdown(owner);
	CHECK_EQ(async_state(id2, NULL, NULL), -1);
	CHECK_EQ(async_cancel(id2), -1);
	CHECK_EQ(collect(&rec, 1, 10), 1);
	CHECK_EQ(rec.state, ASYNC_CANCELLED);
	CHECK_EQ(rec.value, ASYNC_E_CLOSING);
	CHECK_EQ(releases, 2);
	releases = 0;
	endCase();
}

static void
caseLanes(void)
{
	enum { LANES = 3, PER_LANE = 40 };
	AsyncOwner *owner = async_owner_new("test");
	AsyncOwner *other = async_owner_new("other");
	Lane lanes[LANES];
	int64_t ids[LANES * PER_LANE + 1];
	Rec recs[LANES * PER_LANE + 1];
	int n = 0;

	memset(lanes, 0, sizeof lanes);
	threads(4);
	for (int l = 0; l < LANES; l++) {
#if ASYNC_THREADS
		pthread_mutex_init(&lanes[l].mutex, NULL);
#endif
	}
	for (int i = 0; i < PER_LANE; i++)
		for (int l = 0; l < LANES; l++) {
			State *s = newState(K_LANE);

			s->lane = &lanes[l];
			s->sequence = i;
			s->steps = 3;
			s->spinNs = 20000;
			ids[n++] = submit(owner, s, 100 + l, NULL);
			CHECK(ids[n - 1] > 0);
		}
	CHECK_EQ(collect(recs, n, 20000), n);
	for (int l = 0; l < LANES; l++) {
		CHECK_EQ(lanes[l].overlaps, 0);
		CHECK_EQ(lanes[l].outOfOrder, 0);
		CHECK_EQ(lanes[l].next, PER_LANE);
	}
	/* lanes of different owners are independent: the same value runs at once */
#if ASYNC_THREADS
	{
		State *gate = newState(K_GATE), *noop = newState(K_NOOP);
		int64_t gateId, noopId, noopKey;

		__atomic_store_n(&gateOpen, 0, __ATOMIC_RELEASE);
		gateId = async_submit(owner, &testKind, gate, 1, 7);
		waitStarted(gate);
		noopId = submit(other, noop, 7, &noopKey);
		CHECK_EQ(collect(recs, 1, 5000), 1);
		CHECK_EQ(recs[0].key, noopKey);
		CHECK(async_finished_state(owner, noopId, NULL, NULL) == NULL);	/* not its job */
		CHECK(async_finished_state(other, noopId, NULL, NULL) == noop);
		CHECK(async_finished_state(other, gateId, NULL, NULL) == NULL);
		/* a lane cancelled job by job, in the middle: the next ones run */
		{
			State *b = newState(K_NOOP), *c = newState(K_NOOP);
			int64_t bId = async_submit(owner, &testKind, b, 2, 7);
			int64_t cId = async_submit(owner, &testKind, c, 3, 7);

			CHECK_EQ(async_state(bId, NULL, NULL), ASYNC_QUEUED);
			CHECK_EQ(async_cancel(bId), 1);
			CHECK_EQ(collect(recs, 1, 100), 1);
			CHECK_EQ(recs[0].key, 2);
			CHECK_EQ(recs[0].state, ASYNC_CANCELLED);
			__atomic_store_n(&gateOpen, 1, __ATOMIC_RELEASE);
			CHECK_EQ(collect(recs, 2, 5000), 2);
			CHECK_EQ(recs[0].key, 1);
			CHECK_EQ(recs[1].key, 3);
			CHECK_EQ(recs[1].state, ASYNC_DONE);
			__atomic_store_n(&gateOpen, 0, __ATOMIC_RELEASE);
			CHECK_EQ(async_discard(bId), 1);
			CHECK_EQ(async_discard(cId), 1);
		}
		CHECK_EQ(async_discard(gateId), 1);
		CHECK_EQ(async_discard(noopId), 1);
	}
#endif
	for (int i = 0; i < n; i++)
		CHECK_EQ(async_discard(ids[i]), 1);
	/* in slices: lanes in order too */
	threads(0);
	memset(lanes, 0, sizeof lanes);
	n = 0;
	for (int i = 0; i < 10; i++)
		for (int l = 0; l < LANES; l++) {
			State *s = newState(K_LANE);

			s->lane = &lanes[l];
			s->sequence = i;
			s->steps = 2;
			ids[n++] = submit(owner, s, 100 + l, NULL);
		}
	CHECK_EQ(collect(recs, n, 20000), n);
	for (int l = 0; l < LANES; l++) {
		CHECK_EQ(lanes[l].outOfOrder, 0);
		CHECK_EQ(lanes[l].next, 10);
	}
	for (int i = 0; i < n; i++)
		CHECK_EQ(async_discard(ids[i]), 1);
	async_owner_shutdown(owner);
	async_owner_shutdown(other);
	releases = 0;
	endCase();
}

static void
caseRingOrderAndWrap(void)
{
	AsyncOwner *owner = async_owner_new("test");
	static int64_t ids[5000];
	static int64_t keys[5000];
	static Rec recs[5000];
	int64_t total = 0;
	int64_t highWater;

	threads(0);
	/* order: the slice runner finishes in submit order */
	for (int i = 0; i < 1000; i++)
		ids[i] = submit(owner, newState(K_NOOP), 0, &keys[i]);
	CHECK_EQ(async_run_slice(1000000000), 0);
	for (int got = 0; got < 1000;) {
		int n = drain(recs + got, 7);	/* in batches of 7 */

		CHECK(n > 0);
		got += n;
	}
	for (int i = 0; i < 1000; i++) {
		CHECK_EQ(recs[i].key, keys[i]);
		CHECK_EQ(async_discard(ids[i]), 1);
	}
	/* wrap: 3 x ASYNC_MAX_JOBS jobs through the ring, 5000 at a time */
	while (total < 3 * (int64_t)ASYNC_MAX_JOBS) {
		for (int i = 0; i < 5000; i++)
			ids[i] = submit(owner, newState(K_NOOP), 0, &keys[i]);
		CHECK_EQ(async_run_slice(1000000000), 0);
		CHECK_EQ(drain(recs, 5000), 5000);
		for (int i = 0; i < 5000; i++) {
			CHECK_EQ(recs[i].key, keys[i]);
			CHECK_EQ(async_discard(ids[i]), 1);
		}
		total += 5000;
	}
	highWater = infoSlot(ASYNC_INFO_RING_HIGH_WATER);
	CHECK(highWater >= 5000);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

static void
caseTableFull(void)
{
	AsyncOwner *owner = async_owner_new("test");
	static int64_t ids[ASYNC_MAX_JOBS];
	State shared;
	static const AsyncJobKind plain = { "plain", testStep, NULL };
	Rec rec;
	int64_t extra;

	memset(&shared, 0, sizeof shared);
	shared.kind = K_NOOP;
	threads(0);
	for (int i = 0; i < ASYNC_MAX_JOBS; i++) {
		ids[i] = async_submit(owner, &plain, &shared, i, 0);
		CHECK(ids[i] > 0);
	}
	CHECK_EQ(async_submit(owner, &plain, &shared, -1, 0), ASYNC_E_LIMIT);
	/* finished but not discarded jobs count too */
	CHECK_EQ(async_run_slice(5000000000LL), 0);
	CHECK_EQ(async_submit(owner, &plain, &shared, -1, 0), ASYNC_E_LIMIT);
	/* a discarded job whose record is still in the ring keeps its slot */
	CHECK_EQ(async_discard(ids[0]), 1);
	CHECK_EQ(async_submit(owner, &plain, &shared, -1, 0), ASYNC_E_LIMIT);
	CHECK_EQ(drain(&rec, 1), 1);
	CHECK_EQ(rec.key, 0);
	extra = async_submit(owner, &plain, &shared, -1, 0);
	CHECK(extra > 0);
	CHECK_EQ(extra & 0xFFFFF, ids[0] & 0xFFFFF);	/* the slot of ids[0] */
	CHECK(extra != ids[0]);
	CHECK_EQ(async_submit(owner, &plain, &shared, -1, 0), ASYNC_E_LIMIT);
	async_owner_shutdown(owner);	/* releases all (no release function) */
	for (int got = 0; got < ASYNC_MAX_JOBS;) {
		static Rec many[4096];
		int n = drain(many, 4096);

		CHECK(n > 0);
		got += n;
	}
	endCase();
}

/* Records that reached the ring while no semaphore was set: setting one
 * signals it once for them (later records find the ring not empty and do
 * not signal) */
static void
caseConfigureSignalsRing(void)
{
	AsyncOwner *owner = async_owner_new("test");
	int64_t id;
	long before;
	Rec rec;

	threads(ASYNC_THREADS ? 1 : 0);
	CHECK_EQ(async_configure(-1, 0), ASYNC_THREADS ? 1 : 0);	/* no semaphore */
	before = signals();
	id = submit(owner, newState(K_NOOP), 0, NULL);
	if (!ASYNC_THREADS)
		async_run_slice(1000000);
	while (async_state(id, NULL, NULL) != ASYNC_DONE)
		sleepUs(100);
	CHECK_EQ(signals(), before);
	CHECK_EQ(async_configure(-1, SEMAPHORE), ASYNC_THREADS ? 1 : 0);
	CHECK_EQ(signals(), before + 1);
	/* the ring is empty and the semaphore set: nothing more */
	CHECK_EQ(drain(&rec, 1), 1);
	CHECK_EQ(async_configure(-1, SEMAPHORE), ASYNC_THREADS ? 1 : 0);
	CHECK_EQ(signals(), before + 1);
	CHECK_EQ(async_discard(id), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

/* A budget near INT64_MAX is no deadline (the sum saturates: UBSan in lane
 * asan reports a signed overflow otherwise) */
static void
caseSliceHugeBudget(void)
{
	AsyncOwner *owner = async_owner_new("test");
	int64_t id;
	Rec rec;

	threads(0);
	id = submit(owner, newState(K_NOOP), 0, NULL);
	CHECK_EQ(async_run_slice(INT64_MAX), 0);
	CHECK_EQ(async_run_slice(INT64_MAX - 1), 0);
	CHECK_EQ(async_state(id, NULL, NULL), ASYNC_DONE);
	CHECK_EQ(drain(&rec, 1), 1);
	CHECK_EQ(async_discard(id), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

static void
caseSliceDeadlines(void)
{
	AsyncOwner *owner = async_owner_new("test");
	State *spins[4];
	Rec recs[4];
	int rounds = 0;

	threads(0);
	for (int i = 0; i < 4; i++) {
		spins[i] = newState(K_SPIN);
		spins[i]->spinNs = 300000;	/* 0.3 ms steps */
		spins[i]->steps = 30;
		CHECK(submit(owner, spins[i], 0, NULL) > 0);
	}
	/* 2 ms slices: each takes a few steps, round robin, none starts late */
	while (async_pending()) {
		int64_t t0 = nowNs(), elapsed;
		int left = async_run_slice(2000000);

		elapsed = nowNs() - t0;
		CHECK(left >= 0);
		/* one step at most beyond the deadline (+ 3 ms for a loaded host) */
		CHECK(elapsed < slack(2000000 + 300000 + 3000000));
		rounds += 1;
		CHECK(rounds < 1000);
	}
	CHECK(rounds >= 4 * 30 * 300 / 2000 / 2);
	for (int i = 0; i < 4; i++) {
		CHECK_EQ(spins[i]->lateStarts, 0);
		CHECK_EQ(spins[i]->made, 30);
	}
	CHECK_EQ(collect(recs, 4, 100), 4);
	/* a zero budget runs nothing */
	CHECK(submit(owner, newState(K_NOOP), 0, NULL) > 0);
	CHECK_EQ(async_run_slice(0), 1);
	CHECK_EQ(async_run_slice(-5), 1);
	CHECK_EQ(async_run_slice(1000000), 0);
	CHECK_EQ(collect(recs, 1, 100), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

#if ASYNC_THREADS
/* answers how long the shutdown took */
static int64_t
shutdownOnce(void)
{
	enum { RUNNING = 8, QUEUED = 100 };
	AsyncOwner *owner = async_owner_new("test");
	State *spins[RUNNING];
	Rec recs[RUNNING + QUEUED];
	int64_t t0, elapsed;

	releases = 0;
	threads(RUNNING);
	for (int i = 0; i < RUNNING; i++) {
		spins[i] = newState(K_SPIN);
		spins[i]->spinNs = 1000000;
		submit(owner, spins[i], 0, NULL);
	}
	for (int i = 0; i < QUEUED; i++)
		submit(owner, newState(K_NOOP), 0, NULL);
	for (int i = 0; i < RUNNING; i++)
		waitStarted(spins[i]);
	CHECK_EQ(infoSlot(ASYNC_INFO_RUNNING), RUNNING);
	CHECK_EQ(infoSlot(ASYNC_INFO_QUEUED), QUEUED);
	t0 = nowNs();
	async_owner_shutdown(owner);
	elapsed = nowNs() - t0;
	CHECK_EQ(releases, RUNNING + QUEUED);
	CHECK_EQ(collect(recs, RUNNING + QUEUED, 1000), RUNNING + QUEUED);
	for (int i = 0; i < RUNNING + QUEUED; i++) {
		CHECK_EQ(recs[i].state, ASYNC_CANCELLED);
		CHECK_EQ(recs[i].value, ASYNC_E_CLOSING);
	}
	printf("   (shutdown of %d running and %d queued: %.2f ms)\n", RUNNING, QUEUED, elapsed / 1e6);
	releases = 0;
	endCase();
	return elapsed;
}

/* a machine that is busy with something else may miss the bound, but not three times */
static void
caseShutdown(void)
{
	const int64_t bound = slack(1000000 + 5000000);	/* one step + 5 ms */
	int runs = 1;

	while (shutdownOnce() >= bound) {
		CHECK(runs < 3);
		runs++;
	}
}

static void
caseThreadsZeroAndBack(void)
{
	AsyncOwner *owner = async_owner_new("test");
	int64_t ids[8];
	Rec recs[8];

	threads(4);
	for (int i = 0; i < 4; i++)
		ids[i] = submit(owner, newState(K_NOOP), 0, NULL);
	CHECK_EQ(collect(recs, 4, 5000), 4);
	/* no thread takes a job with threads: 0 */
	threads(0);
	for (int i = 4; i < 8; i++)
		ids[i] = submit(owner, newState(K_NOOP), 0, NULL);
	sleepUs(30000);
	CHECK_EQ(infoSlot(ASYNC_INFO_QUEUED), 4);
	CHECK_EQ(drain(recs, 8), 0);
	/* the pool again: the parked threads take them */
	threads(4);
	CHECK_EQ(collect(recs, 4, 5000), 4);
	/* a smaller pool: one thread keeps working */
	threads(1);
	for (int i = 0; i < 8; i++)
		CHECK_EQ(async_discard(ids[i]), 1);
	for (int i = 0; i < 8; i++)
		ids[i] = submit(owner, newState(K_NOOP), 0, NULL);
	CHECK_EQ(collect(recs, 8, 5000), 8);
	for (int i = 0; i < 8; i++)
		CHECK_EQ(async_discard(ids[i]), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

/* A smaller pool while a lane job runs on a worker that the new size parks:
 * the next job of the lane, queued when that one finishes, must still run
 * (an idle worker below the new size is woken), without any other submit */
static void
caseShrinkLane(void)
{
	AsyncOwner *owner = async_owner_new("test");
	int placed = 0;

	for (int attempt = 0; attempt < 50 && !placed; attempt++) {
		State *x = newState(K_HOLD), *a = newState(K_HOLD), *b = newState(K_NOOP);
		int64_t idX, idA, idB, deadline;
		Rec recs[3];

		x->worker = a->worker = -2;
		/* Start X with targetThreads = 1 so worker 0 must take it; then grow to
		 * 2 so worker 1 takes A deterministically (even under TSan scheduling). */
		threads(1);
		idX = submit(owner, x, 0, NULL);
		waitStarted(x);
		threads(2);
		idA = submit(owner, a, 7, NULL);
		idB = submit(owner, b, 7, NULL);	/* waits in lane 7 */
		waitStarted(a);
		placed = __atomic_load_n(&a->worker, __ATOMIC_ACQUIRE) == 1;
		if (placed) {
			/* X ends on worker 0, which goes idle; then only worker 0 may take jobs */
			__atomic_store_n(&x->open, 1, __ATOMIC_RELEASE);
			CHECK_EQ(collect(recs, 1, 5000), 1);
			threads(1);
			/* A ends on worker 1, which parks: its lane queues B */
			__atomic_store_n(&a->open, 1, __ATOMIC_RELEASE);
			deadline = nowNs() + 2000000000LL;
			while (async_state(idB, NULL, NULL) != ASYNC_DONE) {
				if (nowNs() > deadline) {
					fprintf(stderr, "asyncTest: %s: B still %d after 2 s (pending %d)\n",
						currentCase, async_state(idB, NULL, NULL), async_pending());
					CHECK(!"the lane's next job ran");
				}
				sleepUs(100);
			}
			CHECK_EQ(collect(recs, 2, 5000), 2);
		} else {
			__atomic_store_n(&x->open, 1, __ATOMIC_RELEASE);
			__atomic_store_n(&a->open, 1, __ATOMIC_RELEASE);
			CHECK_EQ(collect(recs, 3, 5000), 3);
		}
		CHECK_EQ(async_discard(idX), 1);
		CHECK_EQ(async_discard(idA), 1);
		CHECK_EQ(async_discard(idB), 1);
	}
	CHECK(placed);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

/* threads: 0 while a lane job runs on a worker: when it finishes, its record
 * is in the ring and the lane's next job is runnable (async_pending), so the
 * image's stepper can run it after the drain; one slice does */
static void
caseSlicesLane(void)
{
	AsyncOwner *owner = async_owner_new("test");
	State *a = newState(K_HOLD), *b = newState(K_NOOP);
	int64_t idA, idB, keyA;
	Rec recs[2];

	threads(2);
	idA = submit(owner, a, 7, &keyA);
	idB = submit(owner, b, 7, NULL);
	waitStarted(a);
	CHECK_EQ(async_configure(0, -1), 0);
	CHECK_EQ(async_run_slice(1000000), 0);		/* B waits in its lane */
	CHECK_EQ(async_state(idB, NULL, NULL), ASYNC_QUEUED);
	__atomic_store_n(&a->open, 1, __ATOMIC_RELEASE);
	while (async_state(idA, NULL, NULL) != ASYNC_DONE)
		sleepUs(100);
	CHECK_EQ(drain(recs, 2), 1);
	CHECK_EQ(recs[0].key, keyA);
	CHECK(async_pending());
	CHECK_EQ(async_run_slice(1000000), 0);
	CHECK_EQ(async_state(idB, NULL, NULL), ASYNC_DONE);
	CHECK_EQ(drain(recs, 2), 1);
	CHECK_EQ(async_discard(idA), 1);
	CHECK_EQ(async_discard(idB), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

static void
caseThreadAttributes(void)
{
	AsyncOwner *owner = async_owner_new("test");
	State *probe = newState(K_PROBE);
	int64_t id;
	Rec rec;

	threads(4);
	id = submit(owner, probe, 0, NULL);
	CHECK_EQ(collect(&rec, 1, 5000), 1);
#ifdef __linux__
	CHECK(probe->stackOk);
	CHECK(probe->maskOk);
	{
		DIR *dir = opendir("/proc/self/task");
		struct dirent *entry;
		int named = 0;

		CHECK(dir != NULL);
		while ((entry = readdir(dir))) {
			char path[300], name[32] = "";
			FILE *f;

			if (entry->d_name[0] == '.')
				continue;
			snprintf(path, sizeof path, "/proc/self/task/%s/comm", entry->d_name);
			f = fopen(path, "r");
			if (f) {
				if (fgets(name, sizeof name, f) && strncmp(name, "pharo-async-", 12) == 0)
					named += 1;
				fclose(f);
			}
		}
		closedir(dir);
		CHECK(named >= 1);
	}
#endif
	CHECK_EQ(async_discard(id), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

/* Every record is announced: the semaphore is signalled when the ring goes
 * from empty to non-empty, and a waiter that drains until it is empty
 * before it waits never sleeps while records wait (no timed fallback here:
 * a wait of 5 s fails the case) */
static void
caseWakeups(void)
{
	enum { JOBS = 20000, IN_FLIGHT = 64 };
	AsyncOwner *owner = async_owner_new("test");
	static int64_t ids[JOBS];
	int64_t triples[3 * 16];
	long seen = signals(), waits = 0;
	int submitted = 0, done = 0;

	threads(4);
	while (done < JOBS) {
		int n;

		while (submitted < JOBS && submitted - done < IN_FLIGHT) {
			ids[submitted] = submit(owner, newState(submitted % 3 ? K_NOOP : K_COUNT), 0, NULL);
			CHECK(ids[submitted] > 0);
			submitted += 1;
		}
		/* drain until empty, in small batches */
		while ((n = async_next_finished(triples, 16)) > 0)
			for (int i = 0; i < n; i++) {
				CHECK_EQ(triples[3 * i + 1], ASYNC_DONE);
				done += 1;
			}
		if (done < submitted) {
			struct timespec ts;

			clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_sec += 5;
			pthread_mutex_lock(&signalLock);
			while (signalCount == seen)
				CHECK(pthread_cond_timedwait(&signalled, &signalLock, &ts) == 0);
			seen = signalCount;
			pthread_mutex_unlock(&signalLock);
			waits += 1;
		}
	}
	for (int i = 0; i < JOBS; i++)
		CHECK_EQ(async_discard(ids[i]), 1);
	printf("   (wakeups: %d jobs, %ld waits, %ld signals)\n", JOBS, waits, seen);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

static volatile int maskedOk;
static void
maskedProbe(void *arg)
{
	sigset_t mask;

	pthread_sigmask(SIG_BLOCK, NULL, &mask);
	maskedOk = arg == (void *)&maskedOk && sigismember(&mask, SIGIO) && sigismember(&mask, SIGUSR1)
		&& !sigismember(&mask, SIGSEGV);
}

static void
caseCallMasked(void)
{
	sigset_t before, after;

	pthread_sigmask(SIG_BLOCK, NULL, &before);
	CHECK(!sigismember(&before, SIGUSR1));
	async_call_masked(maskedProbe, (void *)&maskedOk);
	CHECK(maskedOk);
	pthread_sigmask(SIG_BLOCK, NULL, &after);
	CHECK(!sigismember(&after, SIGUSR1));
	endCase();
}

typedef struct {
	int pending;
	int64_t now;
	int protocol;
} AnyResult;

static void *
anyThreadBody(void *arg)
{
	AnyResult *result = arg;

	result->pending = async_pending();
	result->now = async_now_ns();
	result->protocol = async_protocol();
	return NULL;
}

static void
caseAnyThread(void)
{
	AsyncOwner *owner = async_owner_new("test");
	int64_t id;
	Rec rec;
	pthread_t thread;
	AnyResult result = { -1, 0, 0 };

	threads(0);
	id = submit(owner, newState(K_NOOP), 0, NULL);
	CHECK(pthread_create(&thread, NULL, anyThreadBody, &result) == 0);
	pthread_join(thread, NULL);
	CHECK_EQ(result.pending, 1);
	CHECK(result.now > 0);
	CHECK_EQ(result.protocol, 1);
	CHECK_EQ(async_run_slice(1000000), 0);
	CHECK_EQ(collect(&rec, 1, 100), 1);
	CHECK_EQ(async_discard(id), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}

# ifdef NDEBUG
static void *
wrongThreadBody(void *arg)
{
	int64_t *answers = arg;
	int64_t triples[3];
	int64_t info[ASYNC_INFO_SLOTS];

	answers[0] = async_submit((AsyncOwner *)answers[9], &testKind, NULL, 1, 0);
	answers[1] = async_state(answers[8], NULL, NULL);
	answers[2] = async_cancel(answers[8]);
	answers[3] = async_discard(answers[8]);
	answers[4] = async_next_finished(triples, 1);
	answers[5] = async_configure(3, -1);
	answers[6] = async_run_slice(1000000);
	answers[7] = async_info(info, ASYNC_INFO_SLOTS);
	answers[10] = async_owner_new("elsewhere") == NULL;
	answers[11] = async_finished_state((AsyncOwner *)answers[9], answers[8], NULL, NULL) == NULL;
	return NULL;
}

static void
caseWrongThread(void)
{
	AsyncOwner *owner = async_owner_new("test");
	int64_t answers[12] = { 0 };
	pthread_t thread;
	Rec rec;

	threads(0);
	answers[8] = submit(owner, newState(K_NOOP), 0, NULL);
	answers[9] = (int64_t)(intptr_t)owner;
	CHECK(pthread_create(&thread, NULL, wrongThreadBody, answers) == 0);
	pthread_join(thread, NULL);
	CHECK_EQ(answers[0], ASYNC_E_THREAD);
	CHECK_EQ(answers[1], -1);
	CHECK_EQ(answers[2], -1);
	CHECK_EQ(answers[3], -1);
	CHECK_EQ(answers[4], 0);
	CHECK_EQ(answers[5], -1);
	CHECK_EQ(answers[6], -1);
	CHECK_EQ(answers[7], 0);
	CHECK_EQ(answers[10], 1);
	CHECK_EQ(answers[11], 1);
	CHECK_EQ(infoSlot(ASYNC_INFO_THREADS), 0);	/* unchanged */
	CHECK_EQ(async_state(answers[8], NULL, NULL), ASYNC_QUEUED);
	CHECK_EQ(async_run_slice(1000000), 0);
	CHECK_EQ(collect(&rec, 1, 100), 1);
	CHECK_EQ(async_discard(answers[8]), 1);
	async_owner_shutdown(owner);
	releases = 0;
	endCase();
}
# endif
#endif /* ASYNC_THREADS */


/*** Soak (lane tsan) ***/

#if ASYNC_THREADS
static volatile int soakRunning;

static void *
soakSideThread(void *unused)
{
	long n = 0;

	(void)unused;
	while (__atomic_load_n(&soakRunning, __ATOMIC_ACQUIRE)) {
		n += async_pending();
		if (async_now_ns() <= 0 || async_protocol() != 1)
			abort();
	}
	return (void *)n;
}

static uint64_t rng = 88172645463325252ULL;
static uint64_t
xorshift(void)
{
	rng ^= rng << 13;
	rng ^= rng >> 7;
	rng ^= rng << 17;
	return rng;
}

enum { SUBMITTERS = 8, IN_FLIGHT = 16, MAX_KEYS = 4000000 };

static void
soak(double seconds)
{
	AsyncOwner *owner = async_owner_new("soak");
	static unsigned char reported[MAX_KEYS];
	static int64_t idOfKey[MAX_KEYS];
	int inFlight[SUBMITTERS] = { 0 };
	int64_t submitted = 0, completed = 0, cancels = 0, discardsRunning = 0, keyBase;
	int64_t end = nowNs() + (int64_t)(seconds * 1e9);
	pthread_t side;
	Rec recs[256];
	int64_t triples[3 * 256];
	static int64_t keyOwner[MAX_KEYS];

	currentCase = "soak";
	threads(4);
	keyBase = nextKey;
	__atomic_store_n(&soakRunning, 1, __ATOMIC_RELEASE);
	CHECK(pthread_create(&side, NULL, soakSideThread, NULL) == 0);
	while (nowNs() < end) {
		for (int s = 0; s < SUBMITTERS; s++) {
			while (inFlight[s] < IN_FLIGHT) {
				State *st;
				int r = (int)(xorshift() % 100);
				int64_t key = nextKey++, id;

				CHECK(key - keyBase < MAX_KEYS);
				st = newState(r < 50 ? K_NOOP : r < 85 ? K_SPIN : K_FAIL);
				st->spinNs = 2000 + (int64_t)(xorshift() % 20000);
				st->steps = 1 + (int)(xorshift() % 4);
				st->code = 7;
				id = async_submit(owner, &testKind, st, key, xorshift() % 3 == 0 ? 1 + s : 0);
				CHECK(id > 0);
				idOfKey[key - keyBase] = id;
				keyOwner[key - keyBase] = s;
				inFlight[s] += 1;
				submitted += 1;
				r = (int)(xorshift() % 100);
				if (r < 10) {
					CHECK(async_cancel(id) >= 0);
					cancels += 1;
				} else if (r < 13) {
					CHECK_EQ(async_discard(id), 1);
					discardsRunning += 1;
				}
			}
		}
		{
			int n = async_next_finished(triples, 256);

			for (int i = 0; i < n; i++) {
				int64_t k = triples[3 * i] - keyBase;
				int64_t state = triples[3 * i + 1];

				CHECK(k >= 0 && k < MAX_KEYS);
				CHECK_EQ(reported[k], 0);
				reported[k] = 1;
				CHECK(state >= ASYNC_DONE && state <= ASYNC_CANCELLED);
				inFlight[keyOwner[k]] -= 1;
				completed += 1;
				/* the discarded ones answer not found */
				if (async_state(idOfKey[k], NULL, NULL) >= 0)
					CHECK_EQ(async_discard(idOfKey[k]), 1);
			}
			if (n == 0)
				(void)collect(recs, 0, 1);
		}
	}
	/* the rest */
	while (completed < submitted) {
		int n = async_next_finished(triples, 256);

		for (int i = 0; i < n; i++) {
			int64_t k = triples[3 * i] - keyBase;

			CHECK_EQ(reported[k], 0);
			reported[k] = 1;
			completed += 1;
			if (async_state(idOfKey[k], NULL, NULL) >= 0)
				CHECK_EQ(async_discard(idOfKey[k]), 1);
		}
		if (n == 0)
			sleepUs(100);
	}
	__atomic_store_n(&soakRunning, 0, __ATOMIC_RELEASE);
	pthread_join(side, NULL);
	async_owner_shutdown(owner);
	CHECK_EQ(releases, submitted);
	printf("   (soak %.0f s: %lld jobs, %lld cancels, %lld discards before the end, %.0f jobs/s)\n",
		seconds, (long long)submitted, (long long)cancels, (long long)discardsRunning, submitted / seconds);
	releases = 0;
	endCase();
}

/*** Stress (lane stress) ***/

static void
stress(int rounds)
{
	enum { RUNNING = 64, QUEUED = 1000 };
	int64_t worst = 0, total = 0, cpus, bound;

	currentCase = "stress";
	threads(RUNNING);
	/* One step plus 5 ms for each turn that the 64 spinning workers take on the CPUs: a worker
	 * may wait for a CPU before it sees the cancel.  With 64 CPUs or more that is one step plus
	 * 5 ms; on a CI runner with 4 CPUs (16 turns) 80 ms, where one step plus 5 ms failed 3 runs
	 * of 5 (shutdowns of 5.3 to 24 ms).  A shutdown that waited for the jobs to finish never
	 * ends: these jobs spin until they are cancelled. */
	cpus = infoSlot(ASYNC_INFO_CPUS);
	if (cpus < 1)
		cpus = 1;
	bound = slack(200000 + 5000000 * ((RUNNING + cpus - 1) / cpus));
	for (int round = 0; round < rounds; round++) {
		AsyncOwner *owner = async_owner_new("stress");
		static Rec recs[RUNNING + QUEUED];
		int64_t t0, elapsed, deadline;

		for (int i = 0; i < RUNNING; i++) {
			State *s = newState(K_SPIN);

			s->spinNs = 200000;	/* forever, in 0.2 ms steps */
			CHECK(submit(owner, s, 0, NULL) > 0);
		}
		for (int i = 0; i < QUEUED; i++)
			CHECK(submit(owner, newState(K_NOOP), i % 2 ? 0 : 5, NULL) > 0);
		deadline = nowNs() + 10000000000LL;
		while (infoSlot(ASYNC_INFO_RUNNING) < RUNNING) {
			CHECK(nowNs() < deadline);
			sleepUs(100);
		}
		t0 = nowNs();
		async_owner_shutdown(owner);
		elapsed = nowNs() - t0;
		if (elapsed > worst)
			worst = elapsed;
		total += elapsed;
		if (elapsed >= bound)
			fprintf(stderr, "asyncTest: stress: round %d of %d: shutdown %.2f ms, bound %.1f ms for %lld CPUs (mean so far %.2f ms)\n",
				round + 1, rounds, elapsed / 1e6, bound / 1e6, (long long)cpus, total / 1e6 / (round + 1));
		CHECK(elapsed < bound);
		CHECK_EQ(liveStates, 0);
		CHECK_EQ(collect(recs, RUNNING + QUEUED, 1000), RUNNING + QUEUED);
	}
	printf("   (stress: %d shutdowns of %d running + %d queued, mean %.2f ms, worst %.2f ms, bound %.1f ms for %lld CPUs)\n",
		rounds, RUNNING, QUEUED, total / 1e6 / rounds, worst / 1e6, bound / 1e6, (long long)cpus);
	releases = 0;
	endCase();
}

/*** Fork (lane fork) ***/

static void
forkCase(void)
{
	AsyncOwner *owner = async_owner_new("fork");
	State *spins[4];
	int64_t ids[8];
	pid_t child;
	int status;
	Rec recs[16];

	currentCase = "fork";
	threads(4);
	for (int i = 0; i < 4; i++) {
		spins[i] = newState(K_SPIN);
		spins[i]->spinNs = 500000;
		ids[i] = submit(owner, spins[i], 0, NULL);
	}
	for (int i = 4; i < 8; i++)
		ids[i] = submit(owner, newState(K_NOOP), 9, NULL);	/* one lane: queued behind each other */
	for (int i = 0; i < 4; i++)
		waitStarted(spins[i]);
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		/* the child: every job of the parent FAILED with ASYNC_E_NORUNNER */
		int n = drain(recs, 16), done = 0;

		currentCase = "fork (child)";
		for (int i = 0; i < n; i++)
			if (recs[i].state == ASYNC_FAILED && recs[i].value == ASYNC_E_NORUNNER)
				done += 1;
		/* (a lane job may have finished before the fork; the rest failed) */
		if (n < 4 || done < 4)
			_exit(10 + n);
		for (int i = 0; i < 8; i++)
			if (async_state(ids[i], NULL, NULL) != ASYNC_FAILED && async_state(ids[i], NULL, NULL) != ASYNC_DONE)
				_exit(30 + i);
		/* new jobs run on new threads */
		for (int i = 0; i < 5; i++)
			if (submit(owner, newState(K_NOOP), 0, NULL) <= 0)
				_exit(40);
		if (collect(recs, 5, 5000) != 5)
			_exit(41);
		for (int i = 0; i < 5; i++)
			if (recs[i].state != ASYNC_DONE)
				_exit(42);
		async_owner_shutdown(owner);
		_exit(0);
	}
	CHECK(waitpid(child, &status, 0) == child);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		fprintf(stderr, "asyncTest: fork: the child exited with %d (signal %d)\n",
			WIFEXITED(status) ? WEXITSTATUS(status) : -1, WIFSIGNALED(status) ? WTERMSIG(status) : 0);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	/* the parent's jobs carry on */
	for (int i = 0; i < 4; i++)
		CHECK_EQ(async_state(ids[i], NULL, NULL), ASYNC_RUNNING);
	async_owner_shutdown(owner);
	CHECK_EQ(collect(recs, 8, 5000), 8);
	releases = 0;
	endCase();
}

/*** Signals (lane signals) ***/

# ifdef __linux__
static volatile long handled, handledElsewhere;
static pid_t mainTid;

static void
onSignal(int sig)
{
	(void)sig;
	if ((pid_t)syscall(SYS_gettid) == mainTid)
		__atomic_add_fetch(&handled, 1, __ATOMIC_RELAXED);
	else
		__atomic_add_fetch(&handledElsewhere, 1, __ATOMIC_RELAXED);
}

static void
signalsCase(void)
{
	AsyncOwner *owner = async_owner_new("signals");
	struct sigaction action;
	State *spins[4];
	Rec recs[4];

	currentCase = "signals";
	mainTid = (pid_t)syscall(SYS_gettid);
	memset(&action, 0, sizeof action);
	action.sa_handler = onSignal;
	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESTART;
	CHECK(sigaction(SIGUSR1, &action, NULL) == 0);
	CHECK(sigaction(SIGIO, &action, NULL) == 0);
	threads(4);
	for (int i = 0; i < 4; i++) {
		spins[i] = newState(K_SPIN);
		spins[i]->spinNs = 1000000;
		submit(owner, spins[i], 0, NULL);
	}
	for (int i = 0; i < 4; i++)
		waitStarted(spins[i]);
	for (int i = 0; i < 2000; i++) {
		kill(getpid(), i % 2 ? SIGUSR1 : SIGIO);
		if (i % 50 == 0)
			sleepUs(200);
	}
	sleepUs(20000);
	async_owner_shutdown(owner);
	CHECK_EQ(collect(recs, 4, 5000), 4);
	printf("   (signals: %ld handled on the VM thread, %ld elsewhere)\n", handled, handledElsewhere);
	CHECK(handled > 0);
	CHECK_EQ(handledElsewhere, 0);
	signal(SIGUSR1, SIG_DFL);
	signal(SIGIO, SIG_DFL);
	releases = 0;
	endCase();
}
# endif
#endif /* ASYNC_THREADS */


/*** Main ***/

typedef struct {
	const char *name;
	void (*run)(void);
} Case;

static const Case cases[] = {
	{ "protocol", caseProtocol },
	{ "roundtrip", caseRoundTrip },
	{ "progress-failure", caseProgressAndFailure },
	{ "cancel-queued", caseCancelQueued },
#if ASYNC_THREADS
	{ "cancel-running", caseCancelRunning },
	{ "discard-running", caseDiscardRunning },
#endif
	{ "discard-queued-ids", caseDiscardQueuedAndIds },
	{ "lanes", caseLanes },
	{ "ring", caseRingOrderAndWrap },
	{ "table-full", caseTableFull },
	{ "slice-deadlines", caseSliceDeadlines },
	{ "configure-signals-ring", caseConfigureSignalsRing },
	{ "slice-huge-budget", caseSliceHugeBudget },
#if ASYNC_THREADS
	{ "shutdown", caseShutdown },
	{ "wakeups", caseWakeups },
	{ "threads-zero", caseThreadsZeroAndBack },
	{ "shrink-lane", caseShrinkLane },
	{ "slices-lane", caseSlicesLane },
	{ "thread-attributes", caseThreadAttributes },
	{ "call-masked", caseCallMasked },
	{ "any-thread", caseAnyThread },
# ifdef NDEBUG
	{ "wrong-thread", caseWrongThread },
# endif
#endif
};

int
main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "unit";

	setvbuf(stdout, NULL, _IOLBF, 0);
	{
		const char *scale = getenv("ASYNC_TEST_TIME_SCALE");

		if (scale != NULL && atoi(scale) > 1) {
			timeScale = atoi(scale);
			printf("   (wall-clock bounds times %lld: ASYNC_TEST_TIME_SCALE)\n", (long long)timeScale);
		}
	}
#if ASYNC_THREADS
	if (strcmp(mode, "soak") == 0) {
		soak(argc > 2 ? atof(argv[2]) : 10.0);
		return 0;
	}
	if (strcmp(mode, "stress") == 0) {
		stress(argc > 2 ? atoi(argv[2]) : 1000);
		return 0;
	}
	if (strcmp(mode, "fork") == 0) {
		forkCase();
		return 0;
	}
# ifdef __linux__
	if (strcmp(mode, "signals") == 0) {
		signalsCase();
		return 0;
	}
# endif
#endif
	if (strcmp(mode, "unit") != 0) {
		fprintf(stderr, "asyncTest: unknown mode %s\n", mode);
		return 2;
	}
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		int wanted = argc <= 2;

		for (int a = 2; a < argc; a++)
			wanted |= strcmp(argv[a], cases[i].name) == 0;
		if (!wanted)
			continue;
		currentCase = cases[i].name;
		releases = 0;
		cases[i].run();
	}
	printf("asyncTest: all cases passed (%s, threads %d)\n",
#ifdef NDEBUG
		"NDEBUG",
#else
		"asserts",
#endif
		ASYNC_THREADS);
	return failures ? 1 : 0;
}
