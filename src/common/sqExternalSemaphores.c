/* sqExternalSemaphores.c
 *	Cross-platform thread-safe external semaphore signalling.
 *
 *	Authors: Eliot Miranda & Brad Fowlow & Pablo Tesone & Guillermo Polito
 *
 *	Copyright (c) 2020 Pharo Consortium.
 *	Copyright (c) 2013 3D Immersive Collaboration Consulting, LLC.
 *
 *	All rights reserved.
 *   
 *   This file is part of Squeak.
 * 
 *   Permission is hereby granted, free of charge, to any person obtaining a
 *   copy of this software and associated documentation files (the "Software"),
 *   to deal in the Software without restriction, including without limitation
 *   the rights to use, copy, modify, merge, publish, distribute, sublicense,
 *   and/or sell copies of the Software, and to permit persons to whom the
 *   Software is furnished to do so, subject to the following conditions:
 * 
 *   The above copyright notice and this permission notice shall be included in
 *   all copies or substantial portions of the Software.
 * 
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 *   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 *   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 *   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 *   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 *   FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 *   DEALINGS IN THE SOFTWARE.
 */

#include "sq.h"
#include "assert.h"
#include "atomic.h"
#include "memoryFence.h"
#include "pharovm/semaphores/platformSemaphore.h"
#include "pharovm/interpreter.h"

#if !defined(_WIN32)
#include <signal.h>
#include <pthread.h>
#endif

#if !COGMTVM
sqOSThread ioVMThread; /* initialized in the various <plat>/vm/sqFooMain.c */
#endif


typedef struct {
	int requests;
	int responses;
} SignalRequest;

/* We would like to use something like the following for the tides
	typedef int semidx_t;
 * but apparently
	#define MaxTide ((unsigned semidx_t)-1 >> 1)
 * is not legal; at least clang complains of mismatched parentheses.
 */
static SignalRequest *signalRequests = 0;
static int numSignalRequests = 0;
static volatile sqInt checkSignalRequests;

/* signalSemaphoreWithIndex writes an entry's requests count and checkSignalRequests
 * under requestMutex, but the VM thread reads the counts in the drain loop of
 * doSignalExternalSemaphores without it, and the heartbeat and aio threads read
 * checkSignalRequests (isPendingSemaphores) without it: those accesses are atomic, so
 * that they are not data races (C11) and no compiler may tear, hoist or cache them.
 * The increment is atomic and relaxed (it is ordered by requestMutex against the
 * other writers); the stores of the flag release, the unlocked loads acquire.
 * cl.exe has no __atomic builtins: there volatile accesses fenced by MemoryBarrier
 * (windows.h, which atomic.h includes for it) stand in. */
#if defined(_MSC_VER) && !defined(__clang__)
static __inline int
loadRequests(SignalRequest *r)
{ int n = ((volatile SignalRequest *)r)->requests; MemoryBarrier(); return n; }
static __inline void
incrementRequests(SignalRequest *r)
{ MemoryBarrier(); ((volatile SignalRequest *)r)->requests += 1; MemoryBarrier(); }
static __inline sqInt
loadCheckSignalRequests(void)
{ sqInt flag = checkSignalRequests; MemoryBarrier(); return flag; }
static __inline void
storeCheckSignalRequests(sqInt flag)
{ MemoryBarrier(); checkSignalRequests = flag; MemoryBarrier(); }
#else
# define loadRequests(r) __atomic_load_n(&(r)->requests, __ATOMIC_ACQUIRE)
# define incrementRequests(r) ((void)__atomic_fetch_add(&(r)->requests, 1, __ATOMIC_RELAXED))
# define loadCheckSignalRequests() __atomic_load_n(&checkSignalRequests, __ATOMIC_ACQUIRE)
# define storeCheckSignalRequests(flag) __atomic_store_n(&checkSignalRequests, (flag), __ATOMIC_RELEASE)
#endif

Semaphore* requestMutex;
static Semaphore *initRequestMutex(void);

/* The tide marks define the minimum range of indices into signalRequests that
 * the VM needs to scan.  With potentially thousands of indices to scan this can
 * save significant lengths of time.  Every time the VM responds to requests in
 * doSignalExternalSemaphores it switches tides by resetting the tides not in
 * use to an empty interval, toggling useTideA, and reading the tides in use
 * prior to the toggle.  Hence initialize the tides to an empty interval.
 */
#define MaxTide ((unsigned int)-1 >> 1)
#define MinTide -1
static volatile char useTideA = 1;
static volatile int lowTideA = MaxTide, highTideA = MinTide;
static volatile int lowTideB = MaxTide, highTideB = MinTide;

#define max(a,b) (a > b ? a : b)
#define min(a,b) (a < b ? a : b)

int
ioGetMaxExtSemTableSize(void) { return numSignalRequests; }

usqInt highBit(usqInt);

#if !defined(_WIN32)
static void blockAsynchronousSignals(sigset_t *savedMask);
static void restoreSignalMask(sigset_t *savedMask);
#endif

/* The table grows on the VM thread at start-up and whenever the image enlarges its
 * ExternalSemaphoreTable (vmParameterAt: 49 put:), while other threads and signal
 * handlers may be signalling it.  The new table is allocated (and zeroed) before
 * taking requestMutex; under requestMutex, with the asynchronous signals blocked (see
 * blockAsynchronousSignals), as signalSemaphoreWithIndex holds it while it reads the
 * table's address and size and bumps an entry, the old entries are copied into the
 * new table and the two are swapped: a signal is either counted in the old table
 * before it is copied, or in the new one, never written into freed memory nor lost.
 * The old table is freed after the lock is released and the signal mask restored.
 * Nothing allocates or frees while holding requestMutex: a signal handler that
 * interrupted a thread inside malloc or free, holding the malloc arena's lock, may be
 * waiting for requestMutex, and a VM thread that then waited for the arena's lock
 * under requestMutex would deadlock with it.  If the allocation fails the table keeps
 * its size (callers read it back with ioGetMaxExtSemTableSize).  Only the VM thread
 * writes signalRequests and numSignalRequests, so it reads them unlocked.
 */
void
ioSetMaxExtSemTableSize(int n)
{
#if !defined(_WIN32)
	sigset_t savedMask;
#endif

#if COGMTVM
  /* initialization is a little different in MT. Hack around assert for now */
  if (getVMOSThread())
#endif
	if (numSignalRequests)
		assert(ioOSThreadsEqual(ioCurrentOSThread(),getVMOSThread()));
	if (numSignalRequests < n) {
		int sz = 1 << highBit(n-1);
		SignalRequest *grown, *old;
		assert(sz >= n);
		grown = calloc(sz, sizeof(SignalRequest));
		if (!grown)
			return;
#if !defined(_WIN32)
		blockAsynchronousSignals(&savedMask);
#endif
		requestMutex->wait(requestMutex);
		old = signalRequests;
		if (old)
			memcpy(grown, old, numSignalRequests * sizeof(SignalRequest));
		signalRequests = grown;
		numSignalRequests = sz;
		requestMutex->signal(requestMutex);
#if !defined(_WIN32)
		restoreSignalMask(&savedMask);
#endif
		free(old);
	}
}

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
/* fork() copies only the calling thread.  If another thread held requestMutex at that
 * moment (a ThreadedFFI worker, the socket resolver, a pool thread of the asynchronous
 * jobs, anything that calls signalSemaphoreWithIndex), the child would inherit it
 * locked by a thread that does not exist there, and hang at its first event check
 * (doSignalExternalSemaphores) or its first signal.  So the forking thread takes
 * requestMutex, with the asynchronous signals blocked as every holder does, and the
 * parent releases it after the fork; the child, whose semaphore may still count waiters
 * that are gone, gets a new one.  These handlers are registered when the VM starts,
 * before the asynchronous jobs register theirs (sqAsyncJobs.c, at its first use):
 * prepare handlers run in the reverse order, so a fork takes the jobs' locks first and
 * requestMutex last, the order of a pool thread that signals; child handlers run in
 * the order of registration, so requestMutex is usable again when the jobs' child
 * handler signals the pool's semaphore.
 *
 * The child of a multithreaded process may call only async-signal-safe functions
 * until it execs, and its handler must not allocate (malloc may be locked by a
 * thread that is gone, and other allocators than glibc's do not prepare for fork).
 * So on the POSIX systems with unnamed semaphores requestMutex lives in static
 * storage, and the child initializes its sem_t again in place (sem_init only stores
 * the count).  macOS has no unnamed POSIX semaphores, and libdispatch must not be
 * called in such a child: there the prepare handler, which runs in the parent before
 * the fork, makes a spare dispatch semaphore once, which the parent never waits on
 * (so it has no kernel semaphore yet, which the child could not use), and the child
 * takes it as its requestMutex; the next fork from that child makes its own spare.
 * Only if that spare could not be made does the child signal the old one instead.
 * The spare is made holding forkSpareLock, a mutex of its own, from the prepare
 * to the end of the fork, so that threads that fork at once make one spare (and a
 * child never inherits that lock held by a thread that is gone), and before
 * requestMutex is taken: a signal handler that interrupts malloc in another
 * thread waits for requestMutex (signalSemaphoreWithIndex) while it holds
 * malloc's lock, so malloc must not run under requestMutex.
 */
static sigset_t forkSavedMask;
# if defined(__APPLE__)
static Semaphore *forkSpareMutex;
static pthread_mutex_t forkSpareLock = PTHREAD_MUTEX_INITIALIZER;
# endif

static void
forkPrepare(void)
{
	sigset_t savedMask;

# if defined(__APPLE__)
	pthread_mutex_lock(&forkSpareLock);
	if (!forkSpareMutex)
		forkSpareMutex = platform_semaphore_new(1);
# endif
	blockAsynchronousSignals(&savedMask);
	requestMutex->wait(requestMutex);
	forkSavedMask = savedMask;
}

static void
forkParent(void)
{
	sigset_t savedMask = forkSavedMask;

	requestMutex->signal(requestMutex);
	restoreSignalMask(&savedMask);
# if defined(__APPLE__)
	pthread_mutex_unlock(&forkSpareLock);
# endif
}

static void
forkChild(void)
{
	sigset_t savedMask = forkSavedMask;

	/* the old one is left behind (it may still count the vanished waiters) */
# if defined(__APPLE__)
	if (forkSpareMutex) {
		requestMutex = forkSpareMutex;
		forkSpareMutex = NULL;
	}
	else
		requestMutex->signal(requestMutex);
	pthread_mutex_unlock(&forkSpareLock);	/* (the forking thread's, as in the parent) */
# else
	if (!initRequestMutex())	/* (sem_init of 1 does not fail) */
		requestMutex->signal(requestMutex);
# endif
	restoreSignalMask(&savedMask);
}
#endif

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(__APPLE__)
/* requestMutex in static storage (see forkChild): a binary semaphore, as
 * platform_semaphore_new(1) makes, without allocating; never freed */
static sem_t requestSem;
static Semaphore requestSemaphore;

static Semaphore *
initRequestMutex(void)
{
	if (sem_init(&requestSem, 0, 1) != 0)
		return NULL;
	requestSemaphore.handle = &requestSem;
	requestSemaphore.wait = platform_semaphore_wait;
	requestSemaphore.signal = platform_semaphore_signal;
	requestSemaphore.free = NULL;
	return &requestSemaphore;
}
#else
static Semaphore *
initRequestMutex(void)
{
	return platform_semaphore_new(1);
}
#endif

void
ioInitExternalSemaphores(void)
{
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
	static int forkHandlersInstalled;
#endif

	requestMutex = initRequestMutex();
	if (!requestMutex)
		error("ioInitExternalSemaphores: cannot make the semaphore of the external semaphore table");
	ioSetMaxExtSemTableSize(INITIAL_EXT_SEM_TABLE_SIZE);
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
	if (!forkHandlersInstalled) {
		forkHandlersInstalled = 1;
		pthread_atfork(forkPrepare, forkParent, forkChild);
	}
#endif
}

// This is defined here as there is no common interface for unix AIO and windows AIO
void aioInterruptPoll();

#if !defined(_WIN32)
/*
 * signalSemaphoreWithIndex is called from signal handlers: UnixOSProcessPlugin's
 * SIGCHLD handler, and its handler for any signal the image asks it to forward.
 * It takes requestMutex, which is not reentrant, so a handler interrupting a thread
 * that holds requestMutex would wait forever for its own thread. Therefore every
 * holder of requestMutex blocks all the asynchronous signals while it holds it (the
 * synchronous ones, raised by a fault in this very code, must still reach the VM's
 * crash handler), and restores the caller's mask afterwards instead of unblocking
 * them: a caller that had a signal blocked, such as a handler that runs with its own
 * signal blocked, must still have it blocked. (OSProcess installs its SIGCHLD handler
 * with SA_NODEFER, so that one can still nest when SIGCHLDs come back to back.)
 * pthread_sigmask, because sigprocmask is unspecified in a multithreaded process.
 */
static void
blockAsynchronousSignals(sigset_t *savedMask)
{
	sigset_t blockedSignalSet;

	sigfillset(&blockedSignalSet);
	sigdelset(&blockedSignalSet, SIGSEGV);
	sigdelset(&blockedSignalSet, SIGBUS);
	sigdelset(&blockedSignalSet, SIGILL);
	sigdelset(&blockedSignalSet, SIGFPE);
	sigdelset(&blockedSignalSet, SIGTRAP);
	sigdelset(&blockedSignalSet, SIGSYS);
	pthread_sigmask(SIG_BLOCK, &blockedSignalSet, savedMask);
}

static void
restoreSignalMask(sigset_t *savedMask)
{
	pthread_sigmask(SIG_SETMASK, savedMask, NULL);
}
#endif


/* Signal the external semaphore with the given index.  Answer non-zero on
 * success, zero otherwise.  This function is (should be) thread-safe;
 * multiple threads may attempt to signal the same semaphore without error.
 * An index of zero should be and is silently ignored; a negative one, or one past
 * the table, is refused.  The index is compared as an sqInt, before it is narrowed
 * to the int that indexes the table: 2^32 + 1 must not wrap to 1.
 */

sqInt
signalSemaphoreWithIndex(sqInt index)
{
	int i;

#if !defined(_WIN32)
	sigset_t savedMask;
#endif

	/* An index of zero should be and is silently ignored. */
	if (index <= 0) {
		assert(index == 0);
		return 0;
	}

#if !defined(_WIN32)
	blockAsynchronousSignals(&savedMask);
#endif
	requestMutex->wait(requestMutex);

	/* The table's size and address are read under requestMutex: the VM thread may be
	 * growing it (ioSetMaxExtSemTableSize). */
	assert(index <= numSignalRequests);
	if (index > numSignalRequests) {
		requestMutex->signal(requestMutex);
#if !defined(_WIN32)
		restoreSignalMask(&savedMask);
#endif
		return 0;
	}
	i = (int)(index - 1);

	sqLowLevelMFence();
	incrementRequests(&signalRequests[i]);

	if (useTideA) {
		if(lowTideA > i) lowTideA = i;
		if (highTideA < i) highTideA = i;
	} else {
		if (lowTideB > i) lowTideB = i;
		if (highTideB < i) highTideB = i;
	}

	storeCheckSignalRequests(1);
	forceInterruptCheck();

	requestMutex->signal(requestMutex);

	aioInterruptPoll();

#if !defined(_WIN32)
	restoreSignalMask(&savedMask);
#endif

	return 1;
}

int isPendingSemaphores(){
	return (int)loadCheckSignalRequests();
}

/* Signal any external semaphores for which signal requests exist.
 * Answer whether a context switch occurred.
 * Note we no longer ensure the lock table has at least minTableSize elements.
 * Instead its size is settable at startup from a value in the image header via
 * ioSetMaxExtSemTableSize, which also grows it later under requestMutex.  The
 * entries are read here without the lock: this runs on the VM thread, the only one
 * that moves the table, and their requests counts, which other threads keep
 * incrementing meanwhile, are loaded atomically (loadRequests).
 * externalSemaphoreTableSize bounds the indices scanned.
 */
sqInt
doSignalExternalSemaphores(sqInt externalSemaphoreTableSize)
{
	volatile int i, lowTide, highTide;
	char switched;

#if !defined(_WIN32)
	sigset_t savedMask;

	blockAsynchronousSignals(&savedMask);
#endif
	requestMutex->wait(requestMutex);

	sqLowLevelMFence();
	if (!checkSignalRequests){
		requestMutex->signal(requestMutex);
#if !defined(_WIN32)
		restoreSignalMask(&savedMask);
#endif
		return 0;
	}

	switched = 0;
	storeCheckSignalRequests(0);

	sqLowLevelMFence();
	if (useTideA) {
		lowTideB = MaxTide;
		highTideB = MinTide;
		useTideA = 0;
		sqLowLevelMFence();
		lowTide = lowTideA;
		highTide = highTideA;
	}
	else {
		lowTideA = MaxTide;
		highTideA = MinTide;
		useTideA = 1;
		sqLowLevelMFence();
		lowTide = lowTideB;
		highTide = highTideB;
	}
	sqLowLevelMFence();

	requestMutex->signal(requestMutex);

	/* doing this here saves a bounds check in doSignalSemaphoreWithIndex */
	if (highTide >= externalSemaphoreTableSize)
		highTide = externalSemaphoreTableSize - 1;
	for (i = lowTide; i <= highTide; i++)
		while (signalRequests[i].responses != loadRequests(&signalRequests[i])) {
			if (doSignalSemaphoreWithIndex(i+1))
				switched = 1;
			++signalRequests[i].responses;
		}

#if !defined(_WIN32)
	restoreSignalMask(&savedMask);
#endif

	return switched;
}

#define ExcessSignalsIndex 2

void waitOnExternalSemaphoreIndex(sqInt semaphoreIndex){

    sqInt aSemaphoreOop;

    aSemaphoreOop = getExternalSemaphoreWithIndex(semaphoreIndex);
    doWaitSemaphore(aSemaphoreOop);
}
