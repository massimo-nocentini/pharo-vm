/* forkSignalTest.c -- fork() while threads that are not the pool's signal
 * external semaphores (as the ThreadedFFI worker, the socket resolver and
 * pharoSemaphore.c do): the child must never inherit requestMutex locked.
 *
 * Built by run-c-tests.sh (lane forksig) with src/common/sqAsyncJobs.c and,
 * compiled into this file as tests/semtable/semtableTest.c does, the real
 * src/common/sqExternalSemaphores.c (with tests/semtable/include standing in
 * for the generated headers).  Two cases, ROUNDS forks each (default 200):
 *
 *   pool      a pool job runs, so the asynchronous jobs' child handler
 *             finishes it FAILED and signals the pool's semaphore through
 *             signalSemaphoreWithIndex (requestMutex) in the child
 *   childsig  no pool job; the child runs one event check
 *             (doSignalExternalSemaphores, which takes requestMutex), as the
 *             VM thread of a forked image does at its next interrupt check
 *
 * Two foreign threads call signalSemaphoreWithIndex in a loop during every
 * fork.  A child that does not exit within 2 s is counted hung and killed.
 * Before the fix (requestMutex taken in a pthread_atfork prepare handler of
 * sqExternalSemaphores.c) about a quarter of the children hung in each case.
 *
 * Two more cases check the allocations of the fork handlers (glibc only:
 * this file's malloc, calloc, realloc and free stand in for the C
 * library's, and count; elsewhere they print that they are skipped):
 *
 *   nomalloc  ROUNDS forks: from the first child handler (registered before
 *             the VM's) to the end of the child's event check, the child
 *             calls none of them (malloc is not async-signal-safe in the
 *             child of a multithreaded process; the old forkChild made a new
 *             requestMutex with platform_semaphore_new)
 *   nullsem   platform_semaphore_new answers NULL when its own malloc fails,
 *             and when the platform's semaphore cannot be made (the malloc
 *             of its sem_t fails); it dereferenced NULL in the first case and
 *             answered a Semaphore without a handle in the second
 *
 *   forkSignalTest pool|childsig|nomalloc|nullsem [ROUNDS]
 *
 * Exit status 0 when no child hung and every child exited 0, 1 otherwise.
 */

#if defined(__linux__) && !defined(_GNU_SOURCE)
# define _GNU_SOURCE
#endif

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>

#ifndef SEMTABLE_SOURCE
# define SEMTABLE_SOURCE "../../src/common/sqExternalSemaphores.c"
#endif
#include SEMTABLE_SOURCE
#include "pharovm/asyncJobs.h"

/* The VM's error() (src/debug.c, which this test does not link): glibc's
 * error() of <error.h> resolved the name on Linux, with another signature,
 * and macOS has none */
void
error(char *message)
{
	fprintf(stderr, "forkSignalTest: error: %s\n", message);
	abort();
}

#if defined(__GLIBC__)
/* The C library's allocator under this file's malloc family: in the child,
 * between childCounting's handler and the end of the case, every call
 * counts; failAt makes the failAt-th call from now fail (1 = the next) */
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void __libc_free(void *);
static volatile int counting, allocations, failAt;

static int
allocationFails(void)
{
	if (counting)
		allocations++;
	return failAt > 0 && --failAt == 0;
}
void *malloc(size_t n) { return allocationFails() ? NULL : __libc_malloc(n); }
void *calloc(size_t n, size_t m) { return allocationFails() ? NULL : __libc_calloc(n, m); }
void *realloc(void *p, size_t n) { return allocationFails() ? NULL : __libc_realloc(p, n); }
void free(void *p) { if (counting) allocations++; __libc_free(p); }
static void childCounting(void) { allocations = 0; counting = 1; }
# define ALLOCATIONS_COUNTED 1
#else
# define ALLOCATIONS_COUNTED 0
#endif

#define TABLE 16
#define POOL_SEMAPHORE 3
#define FOREIGN_SEMAPHORE 5

/* The VM functions that sqExternalSemaphores.c calls */
usqInt highBit(usqInt v) { usqInt b = 0; while (v) { b++; v >>= 1; } return b; }
sqInt forceInterruptCheck(void) { return 0; }
void aioInterruptPoll(void) {}
static long delivered[TABLE + 1];
sqInt doSignalSemaphoreWithIndex(sqInt index) { if (index > 0 && index <= TABLE) delivered[index]++; return 0; }
sqInt getExternalSemaphoreWithIndex(sqInt index) { return index; }
void doWaitSemaphore(sqInt semaphore) { (void)semaphore; }
void logAssert(const char *file, const char *function, int line, char *msg)
{
	fprintf(stderr, "assert failed: %s:%d %s: %s\n", file, line, function, msg);
	exit(1);
}

static atomic_int stop;
static atomic_long sent;

static void *
signaller(void *arg)
{
	(void)arg;
	while (!atomic_load(&stop))
		if (signalSemaphoreWithIndex(FOREIGN_SEMAPHORE))
			atomic_fetch_add(&sent, 1);
	return NULL;
}

static volatile int gate;

static int
gateStep(void *state, const AsyncStepContext *ctx)
{
	(void)state;
	if (__atomic_load_n(&gate, __ATOMIC_SEQ_CST) || async_cancelled(ctx))
		return ASYNC_STEP_DONE;
	return ASYNC_STEP_MORE;
}

static const AsyncJobKind gateKind = { "forksig.gate", gateStep, NULL };

static void
sleepMs(long ms)
{
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

	while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
		;
}

/* The cases nomalloc and nullsem (see the header comment) */
static int
allocationCase(const char *mode, int rounds)
{
#if ALLOCATIONS_COUNTED
	int bad = 0, hung = 0;

	if (strcmp(mode, "nullsem") == 0) {
		Semaphore *s;

		failAt = 1;
		s = platform_semaphore_new(1);
		if (s) {
			printf("forkSignalTest nullsem: a Semaphore although its malloc failed\n");
			return 1;
		}
		failAt = 2;
		s = platform_semaphore_new(1);
		failAt = 0;
		if (s) {
			printf("forkSignalTest nullsem: a Semaphore %s although its platform semaphore could not be made\n",
				s->handle ? "with a handle" : "without a handle");
			return 1;
		}
		printf("forkSignalTest nullsem: NULL when the Semaphore or its platform semaphore cannot be made\n");
		return 0;
	}
	/* before the VM's handlers: child handlers run in the order of registration */
	pthread_atfork(NULL, NULL, childCounting);
	ioVMThread = ioCurrentOSThread();
	ioInitExternalSemaphores();
	ioSetMaxExtSemTableSize(TABLE);
	for (int i = 0; i < rounds; i++) {
		int status, waited = 0;
		pid_t pid;

		signalSemaphoreWithIndex(FOREIGN_SEMAPHORE);
		pid = fork();
		if (pid < 0)
			return 3;
		if (pid == 0) {
			/* requestMutex works: a signal, and the event check that takes it and
			 * delivers it (delivered[] counts since the parent started) */
			long before = delivered[FOREIGN_SEMAPHORE];

			signalSemaphoreWithIndex(FOREIGN_SEMAPHORE);
			doSignalExternalSemaphores(TABLE);
			counting = 0;
			if (allocations)
				_exit(20 + (allocations > 20 ? 20 : allocations));
			_exit(delivered[FOREIGN_SEMAPHORE] > before ? 0 : 19);
		}
		for (;;) {
			if (waitpid(pid, &status, WNOHANG) == pid)
				break;
			if (++waited > 2000) {
				hung++;
				kill(pid, SIGKILL);
				waitpid(pid, &status, 0);
				break;
			}
			sleepMs(1);
		}
		if (waited <= 2000 && (!WIFEXITED(status) || WEXITSTATUS(status) != 0)) {
			bad++;
			if (bad <= 5)
				fprintf(stderr, "child %d: exit %d signal %d (19: no signal delivered; 20 + n: n allocations in the child)\n", i,
					WIFEXITED(status) ? WEXITSTATUS(status) : -1, WIFSIGNALED(status) ? WTERMSIG(status) : 0);
		}
		doSignalExternalSemaphores(TABLE);
	}
	printf("forkSignalTest nomalloc: %d forks: %d children hung, %d allocated or failed\n", rounds, hung, bad);
	return hung || bad ? 1 : 0;
#else
	(void)rounds;
	printf("forkSignalTest %s: skipped (the allocations are counted with glibc only)\n", mode);
	return 0;
#endif
}

int
main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "pool";
	int rounds = argc > 2 ? atoi(argv[2]) : 200;
	int pool = strcmp(mode, "pool") == 0;
	pthread_t threads[2];
	AsyncOwner *owner;
	int64_t poolJob = 0;
	int hung = 0, bad = 0;

	if (strcmp(mode, "nomalloc") == 0 || strcmp(mode, "nullsem") == 0)
		return allocationCase(mode, rounds);
	if (!pool && strcmp(mode, "childsig") != 0) {
		fprintf(stderr, "usage: %s pool|childsig|nomalloc|nullsem [ROUNDS]\n", argv[0]);
		return 2;
	}
	ioVMThread = ioCurrentOSThread();
	ioInitExternalSemaphores();
	ioSetMaxExtSemTableSize(TABLE);
	owner = async_owner_new("forksig");
	if (!owner || async_configure(2, POOL_SEMAPHORE) != 2)
		return 3;
	if (pool && (poolJob = async_submit(owner, &gateKind, NULL, 1, 0)) <= 0)
		return 3;
	for (int i = 0; i < 2; i++)
		if (pthread_create(&threads[i], NULL, signaller, NULL))
			return 3;
	while (atomic_load(&sent) < 1000)
		;
	for (int i = 0; i < rounds; i++) {
		int status, waited = 0;
		pid_t pid = fork();

		if (pid < 0)
			return 3;
		if (pid == 0) {
			if (pool) {
				/* the child handler failed the job and signalled the pool */
				int64_t triples[3 * 4];
				int n = async_next_finished(triples, 4);

				if (n != 1 || triples[1] != ASYNC_FAILED || triples[2] != ASYNC_E_NORUNNER)
					_exit(10);
			}
			/* the event check of the child's VM thread */
			doSignalExternalSemaphores(TABLE);
			if (pool && delivered[POOL_SEMAPHORE] != 1)
				_exit(11);
			_exit(0);
		}
		for (;;) {
			if (waitpid(pid, &status, WNOHANG) == pid)
				break;
			if (++waited > 2000) {
				hung++;
				kill(pid, SIGKILL);
				waitpid(pid, &status, 0);
				break;
			}
			sleepMs(1);
		}
		if (waited <= 2000 && (!WIFEXITED(status) || WEXITSTATUS(status) != 0)) {
			bad++;
			if (bad <= 5)
				fprintf(stderr, "child %d: exit %d signal %d\n", i,
					WIFEXITED(status) ? WEXITSTATUS(status) : -1, WIFSIGNALED(status) ? WTERMSIG(status) : 0);
		}
		/* the parent's event check: a child delivers only what is pending at its fork */
		doSignalExternalSemaphores(TABLE);
	}
	atomic_store(&stop, 1);
	for (int i = 0; i < 2; i++)
		pthread_join(threads[i], NULL);
	__atomic_store_n(&gate, 1, __ATOMIC_SEQ_CST);
	async_owner_shutdown(owner);
	doSignalExternalSemaphores(TABLE);
	printf("forkSignalTest %s: %d forks with 2 foreign signalling threads%s: %d children hung, %d bad exits;"
		" %ld foreign signals sent, %ld delivered\n", mode, rounds, pool ? " and a pool job running" : "",
		hung, bad, (long)atomic_load(&sent), delivered[FOREIGN_SEMAPHORE]);
	return hung || bad || delivered[FOREIGN_SEMAPHORE] != atomic_load(&sent) ? 1 : 0;
}
