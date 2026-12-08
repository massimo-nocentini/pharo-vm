/* sqAsyncJobs.c -- asynchronous jobs for plugins (include/pharovm/asyncJobs.h)
 *
 * A plugin submits a job: a step function (its AsyncJobKind) over a state it
 * owns.  The core runs the steps
 *  - natively (ASYNC_THREADS 1), on a pool of up to 64 threads, created
 *    lazily at the submits, min(4, CPUs) by default; with threads: 0, or for
 *    the jobs no thread has taken yet, in async_run_slice on the calling
 *    (VM) thread;
 *  - on Emscripten (ASYNC_THREADS 0), only in async_run_slice, which
 *    vm_resume() calls between the slices of the interpreter
 *    (src/emscripten/emscriptenMain.c).
 * When a job finishes, its {clientKey, state, value} goes into the completion
 * ring and, after the unlock, the pool's one external semaphore is signalled
 * (signalSemaphoreWithIndex, the one thread-safe entry of the VM).  The image
 * drains the ring with async_next_finished.
 *
 * Objects:
 *  - the job table: ASYNC_MAX_JOBS slots, in chunks of 1024 allocated when
 *    first needed; a free list reused FIFO; ids are SmallIntegers,
 *    (1 << 56) | nonce16 << 40 | generation20 << 20 | index20, never
 *    pointers, so that a stale id (an earlier generation of the slot, or an
 *    id of another process) answers not found;
 *  - a slot stays taken from the submit until the job is discarded AND its
 *    record left the ring (every job enters the ring once), so the ring,
 *    ASYNC_MAX_JOBS entries, cannot overflow;
 *  - owners, one per plugin load; lanes, the jobs of one owner that share a
 *    non-zero lane value, run one at a time in submit order (a lane's next
 *    job is queued when the previous one finishes);
 *  - the run queue (FIFO) of the jobs any runner may take; a job the slice
 *    runner stepped and that answered MORE goes back to its tail;
 *  - the workers, each with its own condition variable, idle ones in a LIFO
 *    stack: a submit wakes the most recently idle one, after the unlock.
 *
 * One mutex guards everything but the fields that are atomic: a job's state
 * (read by async_state while it runs), its cancel flag and progress counter
 * (shared with its step), and the count of runnable jobs (async_pending, any
 * thread).  The steps run without the lock.  A job's release runs on the VM
 * thread under the lock, never while a step of the job runs: it must free
 * plain memory only and call no async_* function.
 *
 * Worker threads block every asynchronous signal (the set of
 * blockAsynchronousSignals in sqExternalSemaphores.c), have 4 MiB stacks and
 * are named pharo-async-N.  They are never joined: they belong to the core,
 * which is never unloaded, and async_owner_shutdown waits until no step of
 * its owner runs, after which the plugin's code may be unmapped.  At exit
 * nothing is done: the threads die with the process.  In the child of a
 * fork() the threads do not exist: a pthread_atfork handler marks every
 * queued or running job FAILED with ASYNC_E_NORUNNER, and threads are
 * created again by the next submits.
 */

#if defined(__linux__) && !defined(_GNU_SOURCE)
# define _GNU_SOURCE	/* sched_getaffinity, pthread_setname_np */
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <assert.h>

#include "pharovm/asyncJobs.h"

#ifndef ASYNC_THREADS
# ifdef __EMSCRIPTEN__
#  define ASYNC_THREADS 0
# else
#  define ASYNC_THREADS 1
# endif
#endif

#ifdef _WIN32
# ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
# endif
# include <windows.h>
#else
# include <unistd.h>
#endif

#if ASYNC_THREADS
# include <pthread.h>
# ifndef _WIN32
#  include <signal.h>
# endif
# ifdef __linux__
#  include <sched.h>
# endif
#endif

/* sq.h: the one function of the VM that any thread may call.  sqInt is a
 * pointer-sized integer on every target (long, or long long on 64-bit
 * Windows), as intptr_t is. */
extern intptr_t signalSemaphoreWithIndex(intptr_t semaIndex);

#define INDEX_BITS 20
#define GENERATION_BITS 20
#define INDEX_MASK ((1 << INDEX_BITS) - 1)
#define GENERATION_MASK ((1 << GENERATION_BITS) - 1)
#define ID_TAG ((int64_t)1 << 56)
#define CHUNK_SIZE 1024
#define CHUNKS (ASYNC_MAX_JOBS / CHUNK_SIZE)
#define LANE_BUCKETS 256
#define STACK_SIZE ((size_t)4 << 20)
#define NONE UINT32_MAX

_Static_assert(ASYNC_MAX_JOBS <= (1 << INDEX_BITS), "an index fits its 20 bits");
_Static_assert(ASYNC_MAX_JOBS % CHUNK_SIZE == 0, "whole chunks");

/* where a job is */
enum { IN_RUN_QUEUE, IN_LANE, STEPPING, FINISHED };

typedef struct Job Job;
typedef struct Lane Lane;

struct Job {
	int64_t id;				/* 0: the slot is free */
	int64_t clientKey;
	int64_t lane;
	int64_t value;			/* when finished: the progress count (DONE), the step's code (FAILED), 0 or why (CANCELLED) */
	int64_t cancelValue;	/* the value of a CANCELLED job: 0, or ASYNC_E_CLOSING when its owner closed it */
	volatile int64_t progress;	/* atomic: the step's counter */
	volatile int state;		/* atomic: ASYNC_QUEUED .. ASYNC_CANCELLED */
	volatile int cancel;	/* atomic: non-zero once cancel was asked */
	AsyncOwner *owner;
	const AsyncJobKind *kind;
	void *data;				/* the plugin's state */
	Job *next, *prev;		/* the run queue, a lane's waiting jobs, the zombies */
	Job *ownerNext, *ownerPrev;	/* the owner's jobs, until released */
	Lane *laneRecord;
	uint32_t index;
	uint32_t generation;
	uint32_t nextFree;
	int where;
	int discarded;			/* the image (or the owner's shutdown) gave it up: its id answers not found */
	int released;			/* its release ran */
	int inRing;				/* its record is in the ring */
	int zombie;				/* discarded while it ran: released by the VM thread after it finished */
};

struct Lane {
	AsyncOwner *owner;
	int64_t lane;
	Job *active;			/* the job of the lane that is queued or running */
	Job *waitHead, *waitTail;
	Lane *next;
};

struct AsyncOwner {
	const char *name;
	int closing;
	int steps;				/* the steps of its jobs running now */
	Job *jobs;				/* its jobs not yet released */
#if ASYNC_THREADS
	pthread_cond_t idle;	/* signalled when steps falls to 0 */
#endif
	AsyncOwner *next;
};

typedef struct {
	int64_t clientKey, value, id;
	int state;
	uint32_t index;
} Record;

#if ASYNC_THREADS
typedef struct Worker Worker;
struct Worker {
	pthread_t thread;
	pthread_cond_t cond;
	int index;
	int woken;				/* set by the waker under the lock */
	int idle;				/* waiting in the idle stack */
	int parked;				/* waiting outside it: its index is not below the pool's size */
	Worker *nextIdle;
};
#endif

/* the table */
static Job *chunks[CHUNKS];
static uint32_t slotsMade;		/* slots 0 .. slotsMade - 1 exist */
static uint32_t freeHead = NONE, freeTail = NONE;
static int64_t nonce;			/* 16 bits, random per process */

/* the queues */
static Job *runHead, *runTail;
static volatile int runnable;	/* atomic: the jobs in the run queue */
static Job *zombies;			/* finished jobs whose release the VM thread owes */
static Lane *lanes[LANE_BUCKETS];
static AsyncOwner *owners;

/* the ring */
static Record *ring;
static uint32_t ringHead, ringCount, ringHighWater;

/* statistics */
static int64_t queuedCount, runningCount, finishedCount, submittedTotal, completedTotal;

/* configuration */
static int64_t poolSemaphore;
static int targetThreads = -1;	/* -1: not yet set (min(4, CPUs) natively) */
static int cpuCount;
static volatile int initialized;	/* atomic */

#if ASYNC_THREADS
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
/* the workers hold it for reading while they signal; fork() holds it for
 * writing, so that no worker of the pool is inside signalSemaphoreWithIndex
 * (holding the VM's requestMutex) when the process forks */
static pthread_rwlock_t signalGate = PTHREAD_RWLOCK_INITIALIZER;
static Worker *workers[ASYNC_MAX_THREADS];
static int workerCount;			/* threads made (or being made) */
static Worker *idleTop;
static pthread_t vmThread;			/* written once, before vmThreadKnown */
static volatile int vmThreadKnown;	/* atomic */
# ifndef _WIN32
static int forkHandlersInstalled;
# endif
# define LOCK() pthread_mutex_lock(&lock)
# define UNLOCK() pthread_mutex_unlock(&lock)
#else
# define LOCK() ((void)0)
# define UNLOCK() ((void)0)
#endif

#define ATOMIC_LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#define ATOMIC_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)


/*** Clock, CPUs, signals ***/

ASYNC_API(int64_t)
async_now_ns(void)
{
#ifdef _WIN32
	/* any thread may be the first to ask: the frequency (fixed at boot) is
	 * read and published with relaxed atomics, a plain static would be a
	 * data race between two such threads */
	static int64_t frequency;
	int64_t perSecond = __atomic_load_n(&frequency, __ATOMIC_RELAXED);
	LARGE_INTEGER now;

	if (perSecond == 0) {
		LARGE_INTEGER f;

		QueryPerformanceFrequency(&f);
		perSecond = (int64_t)f.QuadPart;
		__atomic_store_n(&frequency, perSecond, __ATOMIC_RELAXED);
	}
	QueryPerformanceCounter(&now);
	return (int64_t)(now.QuadPart / perSecond) * 1000000000LL
		+ (int64_t)(now.QuadPart % perSecond) * 1000000000LL / perSecond;
#else
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
#endif
}

/* The CPUs this process may run on (its affinity on Linux) */
static int
countCPUs(void)
{
#if defined(__EMSCRIPTEN__)
	return 1;
#elif defined(_WIN32)
	SYSTEM_INFO info;

	GetSystemInfo(&info);
	return info.dwNumberOfProcessors > 0 ? (int)info.dwNumberOfProcessors : 1;
#else
	long n;
# if defined(__linux__) && ASYNC_THREADS
	cpu_set_t set;

	if (sched_getaffinity(0, sizeof set, &set) == 0 && CPU_COUNT(&set) > 0)
		return CPU_COUNT(&set);
# endif
	n = sysconf(_SC_NPROCESSORS_ONLN);
	return n > 0 ? (int)n : 1;
#endif
}

#if ASYNC_THREADS && !defined(_WIN32)
/* The set of blockAsynchronousSignals (sqExternalSemaphores.c): every signal
 * but the synchronous ones, which a fault in the running code raises */
static void
blockAsynchronousSignals(sigset_t *saved)
{
	sigset_t set;

	sigfillset(&set);
	sigdelset(&set, SIGSEGV);
	sigdelset(&set, SIGBUS);
	sigdelset(&set, SIGILL);
	sigdelset(&set, SIGFPE);
	sigdelset(&set, SIGTRAP);
	sigdelset(&set, SIGSYS);
	pthread_sigmask(SIG_BLOCK, &set, saved);
}
#endif

ASYNC_API(void)
async_call_masked(void (*fn)(void *), void *arg)
{
#if ASYNC_THREADS && !defined(_WIN32)
	sigset_t saved;

	blockAsynchronousSignals(&saved);
	fn(arg);
	pthread_sigmask(SIG_SETMASK, &saved, NULL);
#else
	fn(arg);
#endif
}

ASYNC_API(int)
async_protocol(void)
{
	return ASYNC_PROTOCOL;
}

ASYNC_API(int)
async_pending(void)
{
	return ATOMIC_LOAD(&runnable) > 0;
}


/*** The VM thread ***/

/* Whether the caller is the VM thread: the thread of the first
 * async_owner_new or async_configure.  A debug build aborts on another
 * thread; a release build answers false, and the caller an error. */
static int
onVMThread(void)
{
#if ASYNC_THREADS
	pthread_t self = pthread_self();
	int ok;

	if (!ATOMIC_LOAD(&vmThreadKnown)) {
		LOCK();
		if (!vmThreadKnown) {
			vmThread = self;
			ATOMIC_STORE(&vmThreadKnown, 1);
		}
		UNLOCK();
	}
	ok = pthread_equal(vmThread, self);
	assert(ok && "an async_* function of the VM thread was called on another thread");
	return ok;
#else
	return 1;
#endif
}


/*** Ids and the table ***/

static Job *
slotAt(uint32_t index)
{
	return &chunks[index / CHUNK_SIZE][index % CHUNK_SIZE];
}

static void
initNonce(void)
{
	uint64_t seed;

	if (nonce)
		return;
	seed = (uint64_t)async_now_ns() ^ ((uint64_t)(uintptr_t)&seed << 7);
#ifdef _WIN32
	seed ^= (uint64_t)GetCurrentProcessId() << 32;
#else
	seed ^= (uint64_t)getpid() << 32;
#endif
	seed ^= seed >> 33;
	seed *= 0xff51afd7ed558ccdULL;
	seed ^= seed >> 33;
	nonce = (int64_t)(seed & 0xFFFF) | 1;
}

/* A job of this id, discarded or not; NULL when the id is stale or not one */
static Job *
lookup(int64_t id)
{
	uint32_t index;
	Job *job;

	if ((id & ~(((int64_t)1 << 57) - 1)) != 0 || !(id & ID_TAG))
		return NULL;
	index = (uint32_t)(id & INDEX_MASK);
	if (index >= slotsMade)
		return NULL;
	job = slotAt(index);
	return job->id == id ? job : NULL;
}

/* A live job of this id: not discarded */
static Job *
lookupLive(int64_t id)
{
	Job *job = lookup(id);

	return job && !job->discarded ? job : NULL;
}

/* A free slot, or NULL (ASYNC_E_LIMIT, or *noMemory) */
static Job *
takeSlot(int *noMemory)
{
	uint32_t index;
	uint32_t generation;
	Job *job;

	*noMemory = 0;
	if (freeHead != NONE) {
		index = freeHead;
		job = slotAt(index);
		freeHead = job->nextFree;
		if (freeHead == NONE)
			freeTail = NONE;
	} else {
		if (slotsMade >= ASYNC_MAX_JOBS)
			return NULL;
		index = slotsMade;
		if (!chunks[index / CHUNK_SIZE]) {
			chunks[index / CHUNK_SIZE] = calloc(CHUNK_SIZE, sizeof(Job));
			if (!chunks[index / CHUNK_SIZE]) {
				*noMemory = 1;
				return NULL;
			}
		}
		slotsMade += 1;
		job = slotAt(index);
	}
	generation = (job->generation + 1) & GENERATION_MASK;
	memset(job, 0, sizeof *job);
	job->index = index;
	job->generation = generation;
	job->nextFree = NONE;
	job->id = ID_TAG | (nonce << 40) | ((int64_t)generation << INDEX_BITS) | index;
	return job;
}

static void
freeSlot(Job *job)
{
	job->id = 0;
	job->nextFree = NONE;
	if (freeTail == NONE)
		freeHead = job->index;
	else
		slotAt(freeTail)->nextFree = job->index;
	freeTail = job->index;
}


/*** Queues ***/

static void
runAppend(Job *job)
{
	job->where = IN_RUN_QUEUE;
	job->next = NULL;
	job->prev = runTail;
	if (runTail)
		runTail->next = job;
	else
		runHead = job;
	runTail = job;
	ATOMIC_STORE(&runnable, runnable + 1);
}

static void
runRemove(Job *job)
{
	if (job->prev)
		job->prev->next = job->next;
	else
		runHead = job->next;
	if (job->next)
		job->next->prev = job->prev;
	else
		runTail = job->prev;
	job->next = job->prev = NULL;
	ATOMIC_STORE(&runnable, runnable - 1);
}

static Job *
runPop(void)
{
	Job *job = runHead;

	if (job)
		runRemove(job);
	return job;
}

static unsigned
laneBucket(AsyncOwner *owner, int64_t lane)
{
	uint64_t h = (uint64_t)lane * 0x9E3779B97F4A7C15ULL ^ (uint64_t)(uintptr_t)owner;

	return (unsigned)((h ^ (h >> 29)) % LANE_BUCKETS);
}

static Lane *
laneFind(AsyncOwner *owner, int64_t lane, int create)
{
	unsigned bucket = laneBucket(owner, lane);
	Lane *each;

	for (each = lanes[bucket]; each; each = each->next)
		if (each->owner == owner && each->lane == lane)
			return each;
	if (!create)
		return NULL;
	each = calloc(1, sizeof *each);
	if (!each)
		return NULL;
	each->owner = owner;
	each->lane = lane;
	each->next = lanes[bucket];
	lanes[bucket] = each;
	return each;
}

static void
laneFree(Lane *record)
{
	Lane **link = &lanes[laneBucket(record->owner, record->lane)];

	while (*link != record)
		link = &(*link)->next;
	*link = record->next;
	free(record);
}

/* Takes a waiting job out of its lane */
static void
laneRemoveWaiting(Job *job)
{
	Lane *record = job->laneRecord;

	if (job->prev)
		job->prev->next = job->next;
	else
		record->waitHead = job->next;
	if (job->next)
		job->next->prev = job->prev;
	else
		record->waitTail = job->prev;
	job->next = job->prev = NULL;
}

/* The active job of a lane finished: queues the next one (answers it), or
 * frees the lane */
static Job *
laneAdvance(Job *job)
{
	Lane *record = job->laneRecord;
	Job *next;

	job->laneRecord = NULL;
	if (!record || record->active != job)
		return NULL;
	next = record->waitHead;
	if (!next) {
		laneFree(record);
		return NULL;
	}
	record->waitHead = next->next;
	if (record->waitHead)
		record->waitHead->prev = NULL;
	else
		record->waitTail = NULL;
	next->next = next->prev = NULL;
	record->active = next;
	runAppend(next);
	return next;
}

static void
ownerAdd(AsyncOwner *owner, Job *job)
{
	job->ownerPrev = NULL;
	job->ownerNext = owner->jobs;
	if (owner->jobs)
		owner->jobs->ownerPrev = job;
	owner->jobs = job;
}

static void
ownerRemove(Job *job)
{
	AsyncOwner *owner = job->owner;

	if (!owner)
		return;
	if (job->ownerPrev)
		job->ownerPrev->ownerNext = job->ownerNext;
	else
		owner->jobs = job->ownerNext;
	if (job->ownerNext)
		job->ownerNext->ownerPrev = job->ownerPrev;
	job->ownerNext = job->ownerPrev = NULL;
}


/*** Finishing and releasing ***/

/* The job leaves the queues for good: its state, its record in the ring,
 * the next job of its lane.  Answers whether the pool's semaphore must be
 * signalled (after the unlock): only when the ring was empty, since the
 * image drains it until async_next_finished answers 0 before it waits again
 * (a record appended after that drain finds the ring empty and signals;
 * one appended before it is drained with it).  One signal per batch instead
 * of one per job: a signal costs the worker about 0.4 us and wakes the VM
 * thread from poll(). */
static int
finish(Job *job, int state, int64_t value)
{
	Record *record;
	int wasEmpty = ringCount == 0;

	if (ATOMIC_LOAD(&job->state) == ASYNC_RUNNING)
		runningCount -= 1;
	else
		queuedCount -= 1;
	job->value = value;
	job->where = FINISHED;
	ATOMIC_STORE(&job->state, state);
	if (!job->discarded)
		finishedCount += 1;
	completedTotal += 1;
	record = &ring[(ringHead + ringCount) % ASYNC_MAX_JOBS];
	record->clientKey = job->clientKey;
	record->state = state;
	record->value = value;
	record->id = job->id;
	record->index = job->index;
	ringCount += 1;
	if (ringCount > ringHighWater)
		ringHighWater = ringCount;
	job->inRing = 1;
	laneAdvance(job);
	return wasEmpty && poolSemaphore > 0;
}

/* VM thread: the plugin's release of a finished job, once; the slot is
 * freed when the record has left the ring */
static void
release(Job *job)
{
	if (!job->released) {
		job->released = 1;
		ownerRemove(job);
		if (job->kind && job->kind->release)
			job->kind->release(job->data);
		job->kind = NULL;
		job->data = NULL;
		job->owner = NULL;
	}
	if (!job->inRing)
		freeSlot(job);
}

/* VM thread: the jobs discarded while they ran, now finished */
static void
releaseZombies(void)
{
	while (zombies) {
		Job *job = zombies;

		zombies = job->next;
		job->next = NULL;
		job->zombie = 0;
		release(job);
	}
}

/* The answer of the last step of a job that was taken by a runner (the
 * lock is held): finishes it, unless it answered MORE without a cancel
 * (answers 0 then, and the caller puts it back).  Answers -1 when it did
 * not finish, else whether to signal. */
static int
stepsEnded(Job *job, int answer, int cancelSeen)
{
	int state;
	int64_t value;
	int signal;

	job->owner->steps -= 1;
#if ASYNC_THREADS
	if (job->owner->steps == 0)
		pthread_cond_broadcast(&job->owner->idle);
#endif
	if (answer == ASYNC_STEP_DONE) {
		state = ASYNC_DONE;
		value = ATOMIC_LOAD(&job->progress);
	} else if (answer < 0) {
		state = ASYNC_FAILED;
		value = answer;
	} else if (cancelSeen || ATOMIC_LOAD(&job->cancel)) {
		state = ASYNC_CANCELLED;
		value = job->cancelValue;
	} else {
		return -1;
	}
	signal = finish(job, state, value);
	if (job->discarded) {
		job->zombie = 1;
		job->next = zombies;
		zombies = job;
	}
	return signal;
}

/* A runner takes the job from the run queue */
static void
startSteps(Job *job)
{
	job->where = STEPPING;
	if (ATOMIC_LOAD(&job->state) == ASYNC_QUEUED) {
		queuedCount -= 1;
		runningCount += 1;
		ATOMIC_STORE(&job->state, ASYNC_RUNNING);
	}
	job->owner->steps += 1;
}

static void
signalPool(int64_t index)
{
	if (index <= 0)
		return;
#if ASYNC_THREADS
	pthread_rwlock_rdlock(&signalGate);
#endif
	signalSemaphoreWithIndex((intptr_t)index);
#if ASYNC_THREADS
	pthread_rwlock_unlock(&signalGate);
#endif
}

/* Cancels a job that no runner holds now: it finishes CANCELLED at once
 * (the lock is held).  Answers whether to signal. */
static int
cancelNow(Job *job, int64_t value)
{
	ATOMIC_STORE(&job->cancel, 1);
	if (job->where == IN_RUN_QUEUE)
		runRemove(job);
	else if (job->where == IN_LANE)
		laneRemoveWaiting(job);
	return finish(job, ASYNC_CANCELLED, value);
}


/*** The pool ***/

#if ASYNC_THREADS

static void
setThreadName(int index)
{
	char name[16];
	int i = 0, n = index;
	char digits[4];
	int d = 0;

	memcpy(name, "pharo-async-", 12);
	i = 12;
	do {
		digits[d++] = (char)('0' + n % 10);
		n /= 10;
	} while (n && d < 3);
	while (d)
		name[i++] = digits[--d];
	name[i] = 0;
#if defined(__APPLE__)
	pthread_setname_np(name);
#elif defined(__linux__)
	pthread_setname_np(pthread_self(), name);
#elif defined(_WIN32)
	{
		typedef HRESULT (WINAPI *SetDescription)(HANDLE, PCWSTR);
		HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
		SetDescription set = kernel ? (SetDescription)(void (*)(void))GetProcAddress(kernel, "SetThreadDescription") : NULL;
		WCHAR wide[16];

		if (set) {
			for (int k = 0; k <= i; k++)
				wide[k] = (WCHAR)name[k];
			set(GetCurrentThread(), wide);
		}
	}
#else
	(void)name;
#endif
}

/* Runs the steps of a job taken from the run queue until it ends */
static int
runSteps(Job *job, int worker, int *cancelSeen)
{
	AsyncStepContext context;
	int answer;

	context.deadlineNs = INT64_MAX;
	context.cancel = &job->cancel;
	context.progress = &job->progress;
	context.worker = worker;
	*cancelSeen = 0;
	for (;;) {
		if (ATOMIC_LOAD(&job->cancel)) {
			*cancelSeen = 1;
			return ASYNC_STEP_MORE;
		}
		answer = job->kind->step(job->data, &context);
		if (answer != ASYNC_STEP_DONE && answer >= 0)
			answer = ASYNC_STEP_MORE;
		if (answer != ASYNC_STEP_MORE)
			return answer;
	}
}

/* Pops an idle worker that may take jobs (index < targetThreads) and marks
 * it woken; the others leave the stack parked, for async_configure.  Lock
 * held. */
static Worker *
popIdle(void)
{
	while (idleTop) {
		Worker *worker = idleTop;

		idleTop = worker->nextIdle;
		worker->nextIdle = NULL;
		worker->idle = 0;
		if (worker->index < targetThreads) {
			worker->woken = 1;
			return worker;
		}
		worker->parked = 1;
	}
	return NULL;
}

static void *
workerMain(void *argument)
{
	Worker *self = argument;
#ifndef _WIN32
	sigset_t ignored;

	blockAsynchronousSignals(&ignored);	/* (inherited already from the creator, who blocked them) */
#endif
	setThreadName(self->index);
	LOCK();
	for (;;) {
		/* the lock is held here */
		Job *job = self->index < targetThreads ? runPop() : NULL;
		int answer, cancelSeen, signal;
		int64_t semaphore;

		if (!job) {
			self->woken = 0;
			if (self->index < targetThreads) {
				self->idle = 1;
				self->nextIdle = idleTop;
				idleTop = self;
			} else {
				self->parked = 1;
				/* A smaller pool parks this worker, but the job it just ran may
				 * have queued the next job of its lane (laneAdvance), which no
				 * submit announced: hand it to an idle worker below the new size.
				 * Signalled under the lock, so nothing changes in between; no
				 * worker needs making, since workerCount > self->index >=
				 * targetThreads.  A busy one takes it when its job ends; with
				 * threads: 0 none exists, and the image's stepper runs it. */
				if (runHead) {
					Worker *other = popIdle();

					if (other)
						pthread_cond_signal(&other->cond);
				}
			}
			while (!self->woken)
				pthread_cond_wait(&self->cond, &lock);
			continue;
		}
		startSteps(job);
		UNLOCK();
		do {
			answer = runSteps(job, self->index, &cancelSeen);
			LOCK();
			signal = stepsEnded(job, answer, cancelSeen);
			assert(signal >= 0);
			job = NULL;
			if (signal > 0) {
				/* the next job is taken in the same hold of the lock, and
				 * the semaphore signalled after the unlock */
				semaphore = poolSemaphore;
				if (self->index < targetThreads && (job = runPop()))
					startSteps(job);
				UNLOCK();
				signalPool(semaphore);
				if (!job)
					LOCK();
			}
		} while (job);
	}
	return NULL;
}

/* Makes a worker (the lock is NOT held); answers 0, or an error */
static int
makeWorker(void)
{
	Worker *worker;
	pthread_attr_t attributes;
	int index, error;
# ifndef _WIN32
	sigset_t saved;
# endif

	LOCK();
	if (workerCount >= targetThreads || workerCount >= ASYNC_MAX_THREADS) {
		UNLOCK();
		return 0;
	}
	index = workerCount++;
	UNLOCK();
	worker = calloc(1, sizeof *worker);
	if (!worker) {
		error = -1;
		goto failed;
	}
	worker->index = index;
	pthread_cond_init(&worker->cond, NULL);
	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, STACK_SIZE);
	pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
# ifndef _WIN32
	blockAsynchronousSignals(&saved);	/* the thread starts with them blocked */
# endif
	error = pthread_create(&worker->thread, &attributes, workerMain, worker);
# ifndef _WIN32
	pthread_sigmask(SIG_SETMASK, &saved, NULL);
# endif
	pthread_attr_destroy(&attributes);
	if (error) {
		pthread_cond_destroy(&worker->cond);
		free(worker);
		goto failed;
	}
	LOCK();
	workers[index] = worker;
	UNLOCK();
	return 0;
failed:
	LOCK();
	/* only the last index can be given back; a hole would never be refilled */
	if (workerCount == index + 1)
		workerCount = index;
	UNLOCK();
	return error ? error : -1;
}

/* For the runnable jobs: an idle worker to wake (marked woken), or whether
 * to make one while the pool is below its size.  Lock held. */
static Worker *
pickRunner(int *make)
{
	Worker *worker = NULL;

	*make = 0;
	if (!runHead || targetThreads <= 0)
		return NULL;
	worker = popIdle();
	*make = !worker && workerCount < targetThreads;
	return worker;
}

/* After the unlock: the condition variable is signalled without the mutex,
 * so the woken worker does not block on it (1-3 us less per job, U-async 2.1) */
static void
startRunner(Worker *worker, int make)
{
	if (worker)
		pthread_cond_signal(&worker->cond);
	else if (make)
		makeWorker();
}

/* Wakes or makes a runner for the runnable jobs.  The lock is NOT held. */
static void
wakeOrMake(void)
{
	Worker *worker;
	int make;

	LOCK();
	worker = pickRunner(&make);
	UNLOCK();
	startRunner(worker, make);
}

# ifndef _WIN32
/* fork(): see the header comment */
static void
forkPrepare(void)
{
	pthread_mutex_lock(&lock);
	pthread_rwlock_wrlock(&signalGate);
}

static void
forkParent(void)
{
	pthread_rwlock_unlock(&signalGate);
	pthread_mutex_unlock(&lock);
}

static void
forkChild(void)
{
	AsyncOwner *owner;
	int signal = 0;
	uint32_t index;

	/* the forking thread held both: they are made again, unlocked.  The
	 * gate takes the static initializer: Darwin's pthread_rwlock_init answers
	 * EBUSY for a held rwlock and leaves it write-locked, so every worker of
	 * the child blocked in signalPool after its first job; and an unlock is no
	 * way either, since glibc tells a writer by its thread id, another in the
	 * child (Darwin's pthread_mutex_init has no such check) */
	pthread_mutex_init(&lock, NULL);
	{
		static const pthread_rwlock_t freshGate = PTHREAD_RWLOCK_INITIALIZER;

		memcpy(&signalGate, &freshGate, sizeof signalGate);
	}
	/* no worker exists here (their structures are left behind) */
	for (int i = 0; i < workerCount; i++)
		workers[i] = NULL;
	workerCount = 0;
	idleTop = NULL;
	vmThread = pthread_self();
	vmThreadKnown = 1;
	for (owner = owners; owner; owner = owner->next) {
		pthread_cond_init(&owner->idle, NULL);
		owner->steps = 0;
	}
	for (index = 0; index < slotsMade; index++) {
		Job *job = slotAt(index);

		if (job->id == 0 || job->where == FINISHED)
			continue;
		if (job->where == IN_RUN_QUEUE)
			runRemove(job);
		else if (job->where == IN_LANE)
			laneRemoveWaiting(job);
		signal |= finish(job, ASYNC_FAILED, ASYNC_E_NORUNNER);
		if (job->discarded) {
			job->zombie = 1;
			job->next = zombies;
			zombies = job;
		}
	}
	/* (the lanes of the jobs above emptied: laneAdvance queued a job only
	 * when one was waiting, and those were marked FAILED too) */
	while (runHead) {
		Job *job = runPop();

		signal |= finish(job, ASYNC_FAILED, ASYNC_E_NORUNNER);
	}
	/* requestMutex is usable here: sqExternalSemaphores.c's fork handlers, registered
	 * before these, took it before the fork and made it again in the child */
	if (signal)
		signalSemaphoreWithIndex((intptr_t)poolSemaphore);
}
# endif /* !_WIN32 */

#endif /* ASYNC_THREADS */

/* The defaults, the ring and the fork handlers, once (the lock is NOT held) */
static int
initialize(void)
{
	int ok = 1;

	if (ATOMIC_LOAD(&initialized))
		return 1;
	LOCK();
	if (!cpuCount)
		cpuCount = countCPUs();
	if (targetThreads < 0)
		targetThreads = ASYNC_THREADS ? (cpuCount < 4 ? cpuCount : 4) : 0;
	initNonce();
	if (!ring) {
		ring = calloc(ASYNC_MAX_JOBS, sizeof(Record));
		ok = ring != NULL;
	}
#if ASYNC_THREADS && !defined(_WIN32)
	if (!forkHandlersInstalled) {
		forkHandlersInstalled = 1;
		pthread_atfork(forkPrepare, forkParent, forkChild);
	}
#endif
	if (ok)
		ATOMIC_STORE(&initialized, 1);
	UNLOCK();
	return ok;
}


/*** Owners ***/

ASYNC_API(AsyncOwner *)
async_owner_new(const char *moduleName)
{
	AsyncOwner *owner;

	if (!onVMThread() || !initialize())
		return NULL;
	owner = calloc(1, sizeof *owner);
	if (!owner)
		return NULL;
	owner->name = moduleName;
#if ASYNC_THREADS
	pthread_cond_init(&owner->idle, NULL);
#endif
	LOCK();
	owner->next = owners;
	owners = owner;
	UNLOCK();
	return owner;
}

ASYNC_API(void)
async_owner_shutdown(AsyncOwner *owner)
{
	AsyncOwner **link;
	Job *job, *next;
	int signal = 0;
	int64_t semaphore;

	if (!owner || !onVMThread())
		return;
	LOCK();
	releaseZombies();
	owner->closing = 1;
	for (job = owner->jobs; job; job = next) {
		next = job->ownerNext;
		if (job->where == IN_RUN_QUEUE || job->where == IN_LANE)
			signal |= cancelNow(job, ASYNC_E_CLOSING);
		else if (job->where == STEPPING) {
			job->cancelValue = ASYNC_E_CLOSING;
			ATOMIC_STORE(&job->cancel, 1);
		}
	}
	/* bounded by one step of each running job: the steps see the cancel */
#if ASYNC_THREADS
	while (owner->steps > 0)
		pthread_cond_wait(&owner->idle, &lock);
#endif
	assert(owner->steps == 0);
	releaseZombies();
	while (owner->jobs) {
		job = owner->jobs;
		assert(job->where == FINISHED);
		if (!job->discarded) {
			job->discarded = 1;
			finishedCount -= 1;
		}
		release(job);	/* takes it off owner->jobs */
	}
	for (link = &owners; *link; link = &(*link)->next)
		if (*link == owner) {
			*link = owner->next;
			break;
		}
	semaphore = poolSemaphore;
	UNLOCK();
#if ASYNC_THREADS
	pthread_cond_destroy(&owner->idle);
#endif
	free(owner);
	if (signal)
		signalPool(semaphore);
}


/*** Jobs ***/

ASYNC_API(int64_t)
async_submit(AsyncOwner *owner, const AsyncJobKind *kind, void *state, int64_t clientKey, int64_t lane)
{
	Job *job;
	Lane *record = NULL;
	int noMemory;
	int64_t id;
#if ASYNC_THREADS
	Worker *runner;
	int make;
#endif

	if (!onVMThread())
		return ASYNC_E_THREAD;
	if (!owner || !kind || !kind->step)
		return ASYNC_E_ARGUMENT;
	if (!initialize())
		return ASYNC_E_NOMEM;
	LOCK();
#if ASYNC_THREADS
	/* the first thread, before anything is queued: without it, no job runs */
	if (targetThreads > 0 && workerCount == 0) {
		UNLOCK();
		makeWorker();
		LOCK();
		if (workerCount == 0) {
			UNLOCK();
			return ASYNC_E_NORUNNER;
		}
	}
#endif
	releaseZombies();
	if (owner->closing) {
		UNLOCK();
		return ASYNC_E_CLOSING;
	}
	job = takeSlot(&noMemory);
	if (!job) {
		UNLOCK();
		return noMemory ? ASYNC_E_NOMEM : ASYNC_E_LIMIT;
	}
	if (lane != 0) {
		record = laneFind(owner, lane, 1);
		if (!record) {
			freeSlot(job);
			UNLOCK();
			return ASYNC_E_NOMEM;
		}
	}
	job->owner = owner;
	job->kind = kind;
	job->data = state;
	job->clientKey = clientKey;
	job->lane = lane;
	job->state = ASYNC_QUEUED;
	ownerAdd(owner, job);
	queuedCount += 1;
	submittedTotal += 1;
	if (record) {
		job->laneRecord = record;
		if (record->active) {
			job->where = IN_LANE;
			job->next = NULL;
			job->prev = record->waitTail;
			if (record->waitTail)
				record->waitTail->next = job;
			else
				record->waitHead = job;
			record->waitTail = job;
		} else {
			record->active = job;
			runAppend(job);
		}
	} else {
		runAppend(job);
	}
	id = job->id;
#if ASYNC_THREADS
	runner = pickRunner(&make);
	UNLOCK();
	startRunner(runner, make);
#else
	UNLOCK();
#endif
	return id;
}

ASYNC_API(int)
async_state(int64_t id, int64_t *value, int64_t *progress)
{
	Job *job;
	int state;

	if (!onVMThread())
		return -1;
	LOCK();
	job = lookupLive(id);
	if (!job) {
		UNLOCK();
		return -1;
	}
	state = ATOMIC_LOAD(&job->state);
	if (value)
		*value = state >= ASYNC_DONE ? job->value : 0;
	if (progress)
		*progress = ATOMIC_LOAD(&job->progress);
	UNLOCK();
	return state;
}

ASYNC_API(int)
async_cancel(int64_t id)
{
	Job *job;
	int answer, signal = 0;
	int64_t semaphore;

	if (!onVMThread())
		return -1;
	LOCK();
	job = lookupLive(id);
	if (!job)
		answer = -1;
	else if (job->where == FINISHED)
		answer = 0;
	else {
		answer = 1;
		if (job->where == STEPPING)
			ATOMIC_STORE(&job->cancel, 1);
		else
			signal = cancelNow(job, 0);
	}
	semaphore = poolSemaphore;
	UNLOCK();
	if (signal)
		signalPool(semaphore);
	return answer;
}

ASYNC_API(void *)
async_finished_state(AsyncOwner *owner, int64_t id, int *state, int64_t *value)
{
	Job *job;
	void *data = NULL;

	if (!onVMThread())
		return NULL;
	LOCK();
	job = lookupLive(id);
	if (job && job->owner == owner && job->where == FINISHED) {
		data = job->data;
		if (state)
			*state = ATOMIC_LOAD(&job->state);
		if (value)
			*value = job->value;
	}
	UNLOCK();
	return data;
}

ASYNC_API(int)
async_discard(int64_t id)
{
	Job *job;
	int signal = 0;
	int64_t semaphore;

	if (!onVMThread())
		return -1;
	LOCK();
	releaseZombies();
	job = lookupLive(id);
	if (!job) {
		UNLOCK();
		return -1;
	}
	if (job->where != FINISHED) {
		ATOMIC_STORE(&job->cancel, 1);
		if (job->where == STEPPING) {
			/* its runner finishes it, then the VM thread releases it */
			job->discarded = 1;
			UNLOCK();
			return 1;
		}
		signal = cancelNow(job, 0);
	}
	job->discarded = 1;
	finishedCount -= 1;
	release(job);
	semaphore = poolSemaphore;
	UNLOCK();
	if (signal)
		signalPool(semaphore);
	return 1;
}

ASYNC_API(int)
async_next_finished(int64_t *triples, int max)
{
	int n = 0;

	if (!onVMThread() || !triples)
		return 0;
	LOCK();
	releaseZombies();
	while (n < max && ringCount > 0) {
		Record *record = &ring[ringHead];
		Job *job = slotAt(record->index);

		triples[3 * n] = record->clientKey;
		triples[3 * n + 1] = record->state;
		triples[3 * n + 2] = record->value;
		n += 1;
		ringHead = (ringHead + 1) % ASYNC_MAX_JOBS;
		ringCount -= 1;
		assert(job->id == record->id && job->inRing);
		job->inRing = 0;
		if (job->released)
			freeSlot(job);
	}
	UNLOCK();
	return n;
}

ASYNC_API(int)
async_configure(int threads, int64_t semaphoreIndex)
{
	int answer, signal;

	if (!onVMThread() || !initialize())
		return -1;
	if (threads < -1 || threads > ASYNC_MAX_THREADS || semaphoreIndex < -1)
		return -1;
	LOCK();
	if (threads >= 0)
		targetThreads = ASYNC_THREADS ? threads : 0;
	if (semaphoreIndex >= 0)
		poolSemaphore = semaphoreIndex;
	answer = targetThreads;
	/* records that reached the ring while no semaphore was set signalled
	 * nobody, and the next record will not signal either (the ring is not
	 * empty): a new semaphore is signalled for them */
	signal = semaphoreIndex > 0 && ringCount > 0;
#if ASYNC_THREADS
	/* the workers that a smaller pool parked may take jobs again: back onto
	 * the idle stack, where the wake-ups below and the submits find them */
	for (int i = 0; i < workerCount && i < targetThreads; i++) {
		Worker *worker = workers[i];

		if (worker && worker->parked) {
			worker->parked = 0;
			worker->idle = 1;
			worker->nextIdle = idleTop;
			idleTop = worker;
		}
	}
#endif
	UNLOCK();
	if (signal)
		signalPool(semaphoreIndex);
#if ASYNC_THREADS
	/* as many wake-ups as there are runnable jobs, up to the pool's size */
	for (int i = 0; i < targetThreads && async_pending(); i++)
		wakeOrMake();
#endif
	return answer;
}

ASYNC_API(int)
async_info(int64_t *slots, int n)
{
	int64_t values[ASYNC_INFO_SLOTS];
	int count;

	if (!onVMThread() || !initialize() || !slots || n <= 0)
		return 0;
	LOCK();
	values[ASYNC_INFO_PROTOCOL] = ASYNC_PROTOCOL;
#ifdef __EMSCRIPTEN__
	values[ASYNC_INFO_MODE] = ASYNC_MODE_WASM;
#else
	values[ASYNC_INFO_MODE] = targetThreads > 0 ? ASYNC_MODE_THREADS : ASYNC_MODE_SLICES;
#endif
	values[ASYNC_INFO_THREADS] = targetThreads;
	values[ASYNC_INFO_MAX_THREADS] = ASYNC_THREADS ? ASYNC_MAX_THREADS : 0;
	values[ASYNC_INFO_CPUS] = cpuCount;
	values[ASYNC_INFO_QUEUED] = queuedCount;
	values[ASYNC_INFO_RUNNING] = runningCount;
	values[ASYNC_INFO_FINISHED] = finishedCount;
	values[ASYNC_INFO_SUBMITTED] = submittedTotal;
	values[ASYNC_INFO_COMPLETED] = completedTotal;
	values[ASYNC_INFO_RING_HIGH_WATER] = ringHighWater;
	values[ASYNC_INFO_SEMAPHORE] = poolSemaphore;
	UNLOCK();
	count = n < ASYNC_INFO_SLOTS ? n : ASYNC_INFO_SLOTS;
	memcpy(slots, values, (size_t)count * sizeof(int64_t));
	return count;
}


/*** The slice runner ***/

ASYNC_API(int)
async_run_slice(int64_t budgetNs)
{
	int64_t deadline;
	int left, signal = 0;
	int64_t semaphore;

	if (!onVMThread())
		return -1;
	deadline = async_now_ns();
	/* saturated: a budget near INT64_MAX means no deadline, not an overflow */
	if (budgetNs > 0)
		deadline = budgetNs > INT64_MAX - deadline ? INT64_MAX : deadline + budgetNs;
	LOCK();
	releaseZombies();
	for (;;) {
		AsyncStepContext context;
		Job *job;
		int answer, cancelSeen = 0, ended;

		/* no step starts after the deadline */
		if (!runHead || async_now_ns() >= deadline)
			break;
		job = runPop();
		startSteps(job);
		UNLOCK();
		if (ATOMIC_LOAD(&job->cancel)) {
			cancelSeen = 1;
			answer = ASYNC_STEP_MORE;
		} else {
			context.deadlineNs = deadline;
			context.cancel = &job->cancel;
			context.progress = &job->progress;
			context.worker = -1;
			answer = job->kind->step(job->data, &context);
			if (answer != ASYNC_STEP_DONE && answer >= 0)
				answer = ASYNC_STEP_MORE;
		}
		LOCK();
		ended = stepsEnded(job, answer, cancelSeen);
		if (ended < 0)
			runAppend(job);	/* MORE: the next runnable job goes first */
		else
			signal |= ended;
		releaseZombies();
	}
	left = runnable;
	semaphore = poolSemaphore;
	UNLOCK();
	if (signal)
		signalPool(semaphore);
#if ASYNC_THREADS
	if (left > 0)
		wakeOrMake();
#endif
	return left;
}
