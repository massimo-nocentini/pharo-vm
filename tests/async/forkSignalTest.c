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
 *   forkSignalTest pool|childsig [ROUNDS]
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

	if (!pool && strcmp(mode, "childsig") != 0) {
		fprintf(stderr, "usage: %s pool|childsig [ROUNDS]\n", argv[0]);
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
