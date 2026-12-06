/* forkPrepareTest.c -- the macOS fork handlers of the external semaphores
 * (src/common/sqExternalSemaphores.c with __APPLE__), run on Linux against
 * tests/async/macstub's dispatch semaphores (lane forkprep):
 *
 *   race   two threads run the fork handlers' prepare at once (as two
 *          threads that fork at once do), dispatch_semaphore_create made
 *          slow: one spare semaphore must be made, not one per thread (the
 *          check and the store of the spare were outside requestMutex)
 *   fork   three forks: the parent makes its spare once; each child takes
 *          it as its requestMutex, signals through it, and forks a child of
 *          its own, which makes and takes a new spare
 *
 *   forkPrepareTest race|fork
 *
 * Exit status 0 when every check passed. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

volatile int dispatchCreated, dispatchCreateDelayMs;

#ifndef SEMTABLE_SOURCE
# define SEMTABLE_SOURCE "../../src/common/sqExternalSemaphores.c"
#endif
#include SEMTABLE_SOURCE

usqInt highBit(usqInt v) { usqInt b = 0; while (v) { b++; v >>= 1; } return b; }
sqInt forceInterruptCheck(void) { return 0; }
void aioInterruptPoll(void) {}
sqInt doSignalSemaphoreWithIndex(sqInt index) { (void)index; return 0; }
sqInt getExternalSemaphoreWithIndex(sqInt index) { return index; }
void doWaitSemaphore(sqInt semaphore) { (void)semaphore; }
void logAssert(const char *file, const char *function, int line, char *msg)
{
	fprintf(stderr, "assert failed: %s:%d %s: %s\n", file, line, function, msg);
	exit(1);
}

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAILED: " __VA_ARGS__); printf("\n"); } } while (0)

static pthread_barrier_t barrier;

static void *
preparer(void *arg)
{
	(void)arg;
	pthread_barrier_wait(&barrier);
	forkPrepare();
	forkParent();
	return NULL;
}

static int
caseRace(void)
{
	pthread_t a, b;
	int before = dispatchCreated;

	pthread_barrier_init(&barrier, NULL, 2);
	dispatchCreateDelayMs = 50;
	pthread_create(&a, NULL, preparer, NULL);
	pthread_create(&b, NULL, preparer, NULL);
	pthread_join(a, NULL);
	pthread_join(b, NULL);
	dispatchCreateDelayMs = 0;
	CHECK(dispatchCreated - before == 1, "two prepares at once made %d spares", dispatchCreated - before);
	CHECK(forkSpareMutex != NULL, "no spare");
	printf("race: %d spare(s) made by two prepares at once\n", dispatchCreated - before);
	return failures;
}

static int
caseFork(void)
{
	int before = dispatchCreated;

	for (int i = 0; i < 3; i++) {
		Semaphore *spare;
		pid_t pid;
		int status;

		forkPrepare();	/* (pthread_atfork's handlers run them too: the spare exists after this one) */
		forkParent();
		spare = forkSpareMutex;
		pid = fork();
		if (pid == 0) {
			int made = dispatchCreated, gstatus;
			pid_t grandchild;

			if (requestMutex != spare || forkSpareMutex != NULL)
				_exit(10);
			signalSemaphoreWithIndex(3);
			grandchild = fork();
			if (grandchild == 0)
				_exit(requestMutex != NULL && forkSpareMutex == NULL && dispatchCreated == made + 1 ? 0 : 11);
			if (grandchild < 0 || waitpid(grandchild, &gstatus, 0) != grandchild || !WIFEXITED(gstatus))
				_exit(12);
			_exit(WEXITSTATUS(gstatus) ? WEXITSTATUS(gstatus) : forkSpareMutex != NULL ? 0 : 13);
		}
		CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
			"fork %d: child status %d", i, pid > 0 ? status : -1);
		CHECK(forkSpareMutex == spare, "fork %d: the parent's spare changed", i);
	}
	CHECK(dispatchCreated - before == 1, "three forks made %d spares in the parent", dispatchCreated - before);
	printf("fork: %d spare(s) in the parent for 3 forks\n", dispatchCreated - before);
	return failures;
}

int
main(int argc, char **argv)
{
	const char *which = argc > 1 ? argv[1] : "race";

	ioInitExternalSemaphores();
	if (!strcmp(which, "race"))
		caseRace();
	else if (!strcmp(which, "fork"))
		caseFork();
	else {
		fprintf(stderr, "forkPrepareTest race|fork\n");
		return 2;
	}
	printf("forkPrepareTest %s: %s\n", which, failures ? "FAILED" : "ok");
	return failures ? 1 : 0;
}
