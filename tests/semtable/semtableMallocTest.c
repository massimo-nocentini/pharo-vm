/* semtableMallocTest.c: the table grows while signal handlers interrupt malloc.
 *
 * Built and run by run.sh (the malloc lane, without a sanitizer, which would replace
 * malloc).  Like semtableTest.c it compiles src/common/sqExternalSemaphores.c into
 * itself (SEMTABLE_SOURCE) with stubs for the VM functions that file calls.
 *
 * signalSemaphoreWithIndex() runs in signal handlers (OSProcess's SIGCHLD handler
 * and its forwarded signals), so a handler may interrupt a thread inside malloc or
 * free, holding the malloc arena lock, and then wait for requestMutex.  If the VM
 * thread allocated or freed memory while holding requestMutex, as the realloc of
 * ioSetMaxExtSemTableSize did, it would wait for that arena lock: a deadlock.
 *
 * Threads call malloc and free over and over; a sender thread sends SIGUSR1 to the
 * process every 2 us, whose handler signals indices 1..8; the main thread (the VM
 * thread) swaps a fresh 8-entry table in and grows it from 16 to 8192 entries over
 * and over, and drains the requests.  A watchdog thread reports a deadlock when the
 * main thread makes no progress for 5 s.  run.sh runs it with one malloc arena and
 * no tcache (MALLOC_ARENA_MAX=1, GLIBC_TUNABLES=glibc.malloc.tcache_count=0 on
 * glibc), so that every thread shares the arena lock and every malloc takes it.
 *
 *   semtableMallocTest [seconds [mallocThreads]]     defaults 8 and 4
 *
 * Exit status 0 when it ran for the given time, 3 on a deadlock.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#ifndef SEMTABLE_SOURCE
# define SEMTABLE_SOURCE "../../src/common/sqExternalSemaphores.c"
#endif
#include SEMTABLE_SOURCE

/* The VM functions that sqExternalSemaphores.c calls. */

usqInt
highBit(usqInt v)
{
	usqInt bit = 0;

	while (v) { bit++; v >>= 1; }
	return bit;
}

sqInt forceInterruptCheck(void) { return 0; }
void aioInterruptPoll(void) {}
sqInt doSignalSemaphoreWithIndex(sqInt index) { (void)index; return 0; }
sqInt getExternalSemaphoreWithIndex(sqInt index) { return index; }
void doWaitSemaphore(sqInt semaphore) { (void)semaphore; }
void logAssert(const char *file, const char *function, int line, char *msg)
{
	(void)file; (void)function; (void)line; (void)msg;
}

static atomic_long grows, signals, handlersInMalloc;
static atomic_int handlersWaiting, stop;
static _Thread_local volatile int inMalloc;

static void
handler(int signum)
{
	(void)signum;
	if (inMalloc)
		atomic_fetch_add(&handlersInMalloc, 1);
	atomic_fetch_add(&handlersWaiting, 1);
	signalSemaphoreWithIndex(1 + (atomic_fetch_add(&signals, 1) & 7));
	atomic_fetch_sub(&handlersWaiting, 1);
}

static void *
mallocer(void *arg)
{
	unsigned seed = (unsigned)(long)arg;
	void *blocks[64] = {0};
	int k;

	while (!atomic_load(&stop)) {
		k = rand_r(&seed) & 63;
		inMalloc = 1;
		free(blocks[k]);
		blocks[k] = malloc(16 + (rand_r(&seed) & 4095));
		inMalloc = 0;
	}
	for (k = 0; k < 64; k++)
		free(blocks[k]);
	return NULL;
}

static void *
sender(void *arg)
{
	sigset_t mask;
	struct timespec pause = {0, 2000};

	(void)arg;
	sigemptyset(&mask);
	sigaddset(&mask, SIGUSR1);
	pthread_sigmask(SIG_BLOCK, &mask, NULL);
	while (!atomic_load(&stop)) {
		kill(getpid(), SIGUSR1);
		nanosleep(&pause, NULL);
	}
	return NULL;
}

static void *
watchdog(void *arg)
{
	sigset_t mask;
	long last;
	int still = 0;

	(void)arg;
	sigfillset(&mask);
	pthread_sigmask(SIG_BLOCK, &mask, NULL);
	for (;;) {
		last = atomic_load(&grows);
		sleep(1);
		if (atomic_load(&stop))
			return NULL;
		if (last != atomic_load(&grows)) {
			still = 0;
			continue;
		}
		if (++still >= 5) {
			char line[200];
			int n = snprintf(line, sizeof line,
				"semtableMallocTest: DEADLOCK: no grow for 5 s after %ld grows, %ld signals; "
				"%d handlers waiting, %ld handlers interrupted malloc\n",
				last, atomic_load(&signals), atomic_load(&handlersWaiting), atomic_load(&handlersInMalloc));
			if (write(1, line, n) < 0) {}
			_exit(3);
		}
	}
}

int
main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 8;
	int nthreads = argc > 2 ? atoi(argv[2]) : 4;
	pthread_t *threads, senderThread, watchdogThread;
	struct sigaction action;
	time_t end;
	int t, g;

	if (seconds < 1 || nthreads < 1 || !(threads = calloc(nthreads, sizeof(pthread_t)))) {
		fprintf(stderr, "usage: %s [seconds [mallocThreads]]\n", argv[0]);
		return 2;
	}
	memset(&action, 0, sizeof action);
	action.sa_handler = handler;
	action.sa_flags = SA_RESTART;
	sigemptyset(&action.sa_mask);
	sigaction(SIGUSR1, &action, NULL);
	ioVMThread = ioCurrentOSThread();
	ioInitExternalSemaphores();
	for (t = 0; t < nthreads; t++)
		pthread_create(&threads[t], NULL, mallocer, (void *)(long)(t + 1));
	pthread_create(&senderThread, NULL, sender, NULL);
	pthread_create(&watchdogThread, NULL, watchdog, NULL);
	end = time(NULL) + seconds;
	while (time(NULL) < end) {
		/* a fresh 8-entry table, swapped in under the lock and freed outside it */
		SignalRequest *fresh = calloc(8, sizeof(SignalRequest)), *old;
		sigset_t mask;

		if (!fresh) {
			perror("calloc");
			return 2;
		}
		blockAsynchronousSignals(&mask);
		requestMutex->wait(requestMutex);
		old = signalRequests;
		signalRequests = fresh;
		numSignalRequests = 8;
		requestMutex->signal(requestMutex);
		restoreSignalMask(&mask);
		free(old);
		for (g = 4; g <= 13; g++) {
			ioSetMaxExtSemTableSize(1 << g);
			atomic_fetch_add(&grows, 1);
		}
		doSignalExternalSemaphores(ioGetMaxExtSemTableSize());
	}
	atomic_store(&stop, 1);
	pthread_join(senderThread, NULL);
	for (t = 0; t < nthreads; t++)
		pthread_join(threads[t], NULL);
	printf("semtableMallocTest: %d s, %d malloc threads, %ld grows, %ld signals, %ld handlers interrupted malloc: no deadlock\n",
		seconds, nthreads, atomic_load(&grows), atomic_load(&signals), atomic_load(&handlersInMalloc));
	return 0;
}
