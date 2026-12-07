/* sembench.c: helpers for the external semaphore eager cells.
 *   sb_signal(i)        signalSemaphoreWithIndex(i) on the calling (VM) thread
 *   sb_start(i)         starts a thread that, each time sb_ack() is called, signals index i once
 *   sb_ack()            lets that thread signal once
 *   sb_stop()           ends that thread
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>

static long (*sig)(long);
static sem_t go;
static long semIndex;
static atomic_int stopping;
static pthread_t thread;
static int running;

static int lookup(void) { if (!sig) sig = (long (*)(long))dlsym(RTLD_DEFAULT, "signalSemaphoreWithIndex"); return sig != 0; }

long sb_signal(long i) { return lookup() ? sig(i) : -1; }

static void *loop(void *a) {
	(void)a;
	for (;;) {
		while (sem_wait(&go) != 0) ;
		if (atomic_load(&stopping)) return 0;
		sig(semIndex);
	}
}

long sb_start(long i) {
	if (!lookup() || running) return -1;
	semIndex = i; atomic_store(&stopping, 0);
	sem_init(&go, 0, 0);
	if (pthread_create(&thread, 0, loop, 0)) return -2;
	running = 1;
	return 0;
}

void sb_ack(void) { sem_post(&go); }

void sb_stop(void) {
	if (!running) return;
	atomic_store(&stopping, 1); sem_post(&go); pthread_join(thread, 0); sem_destroy(&go); running = 0;
}
