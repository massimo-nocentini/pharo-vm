/* tests/async/macstub/dispatch/dispatch.h -- libdispatch's semaphores over
 * POSIX unnamed semaphores, so that the macOS paths of the external
 * semaphores (src/common/sqExternalSemaphores.c, platformSemaphore.c) run on
 * Linux in lane forkprep.  dispatchCreated counts dispatch_semaphore_create;
 * dispatchCreateDelayMs makes it slower (a wider window for a race). */
#ifndef PHARO_TEST_DISPATCH_STUB
#define PHARO_TEST_DISPATCH_STUB
#include <semaphore.h>
#include <stdlib.h>
#include <time.h>
typedef sem_t *dispatch_semaphore_t;
typedef unsigned long long dispatch_time_t;
#define DISPATCH_TIME_FOREVER (~0ull)
extern volatile int dispatchCreated, dispatchCreateDelayMs;
static inline dispatch_semaphore_t
dispatch_semaphore_create(long value)
{
	sem_t *s = malloc(sizeof *s);

	if (dispatchCreateDelayMs) {
		struct timespec ts = { 0, dispatchCreateDelayMs * 1000000L };
		nanosleep(&ts, NULL);
	}
	if (s && sem_init(s, 0, (unsigned)value) != 0) {
		free(s);
		s = NULL;
	}
	__atomic_add_fetch(&dispatchCreated, 1, __ATOMIC_SEQ_CST);
	return s;
}
static inline long dispatch_semaphore_wait(dispatch_semaphore_t s, dispatch_time_t t) { (void)t; while (sem_wait(s) != 0) ; return 0; }
static inline long dispatch_semaphore_signal(dispatch_semaphore_t s) { sem_post(s); return 0; }
#endif
