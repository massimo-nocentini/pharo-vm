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
 *   sigalloc  for 2 s, a thread runs the prepare and the parent's handler,
 *          dropping the spare each time so that every prepare makes one,
 *          while another thread mallocs and frees and takes SIGUSR1 every
 *          20 us, whose handler signals an external semaphore (requestMutex),
 *          as the VM's signal handlers do: no thread may stall 300 ms (the
 *          spare was made under requestMutex, and a handler that interrupted
 *          malloc waited for requestMutex holding malloc's lock)
 *
 *   forkPrepareTest race|fork|sigalloc
 *
 * Exit status 0 when every check passed. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>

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

static volatile int stop, prepares, signals;
static pthread_t allocatorThread;

static void
onSignal(int sig)
{
	(void)sig;
	__atomic_add_fetch(&signals, 1, __ATOMIC_RELAXED);
	signalSemaphoreWithIndex(1);
}

static void *
allocator(void *arg)
{
	void *blocks[256] = { 0 };

	(void)arg;
	for (unsigned i = 0; !stop; i++) {
		free(blocks[i & 255]);
		blocks[i & 255] = malloc(2000 + (i % 64) * 512);
	}
	for (int k = 0; k < 256; k++)
		free(blocks[k]);
	return NULL;
}

static void *
signaller(void *arg)
{
	(void)arg;
	while (!stop) {
		pthread_kill(allocatorThread, SIGUSR1);
		usleep(20);
	}
	return NULL;
}

static void *
dropper(void *arg)
{
	(void)arg;
	while (!stop) {
		Semaphore *spare;

		forkPrepare();
		spare = forkSpareMutex;
		forkSpareMutex = NULL;
		forkParent();
		if (spare) {
			free(spare->handle);
			free(spare);
		}
		__atomic_add_fetch(&prepares, 1, __ATOMIC_RELAXED);
	}
	return NULL;
}

static int
caseSigalloc(void)
{
	struct sigaction sa;
	pthread_t signallerThread, dropperThread;
	int last = -1, still = 0;

	memset(&sa, 0, sizeof sa);
	sa.sa_handler = onSignal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGUSR1, &sa, NULL);
	printf("sigalloc: 2 s\n");	/* (stdout's buffer is made before the threads run) */
	fflush(stdout);
	pthread_create(&allocatorThread, NULL, allocator, NULL);
	pthread_create(&signallerThread, NULL, signaller, NULL);
	pthread_create(&dropperThread, NULL, dropper, NULL);
	for (int t = 0; t < 20; t++) {
		int p;

		usleep(100000);
		p = __atomic_load_n(&prepares, __ATOMIC_RELAXED);
		if (p != last) {
			last = p;
			still = 0;
		}
		else if (++still >= 3) {
			/* (malloc's lock may be held for good: no stdio; the threads are stuck: no join) */
			char line[128];
			int n = snprintf(line, sizeof line, "FAILED: stalled after %d prepares and %d signals\nforkPrepareTest sigalloc: FAILED\n", p, signals);

			if (write(1, line, (size_t)n) < 0)
				_exit(2);
			_exit(1);
		}
	}
	stop = 1;
	pthread_join(signallerThread, NULL);
	pthread_join(dropperThread, NULL);
	pthread_join(allocatorThread, NULL);
	printf("sigalloc: %d prepares that made a spare, %d signals in malloc's thread, no stall\n", prepares, signals);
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
	else if (!strcmp(which, "sigalloc"))
		caseSigalloc();
	else {
		fprintf(stderr, "forkPrepareTest race|fork|sigalloc\n");
		return 2;
	}
	printf("forkPrepareTest %s: %s\n", which, failures ? "FAILED" : "ok");
	return failures ? 1 : 0;
}
