/* semtableTest.c: the external semaphore table grows while other threads signal it.
 *
 * Built and run by run.sh (under ThreadSanitizer and under AddressSanitizer).  It
 * compiles src/common/sqExternalSemaphores.c into itself (SEMTABLE_SOURCE, by default
 * the file of this tree), with stubs for the few VM functions that file calls, so it
 * needs no VM, image or configured build.  It is compiled with NDEBUG, as the VM is.
 *
 * Each round empties the table, gives it 8 entries, starts the signalling threads,
 * which call signalSemaphoreWithIndex() with the indices 1..2048 over and over, and
 * grows the table 8 times on the main thread (the VM thread), from 8 to 2048 entries,
 * as primitive 49 (vmParameterAt: 49 put:) does when the image enlarges its
 * ExternalSemaphoreTable.  While it waits for the signallers between two grows the
 * main thread drains the requests (doSignalExternalSemaphores(), as the VM does at
 * its interrupt checks), and a poller thread calls isPendingSemaphores() over and
 * over, as the heartbeat and aio threads do: the drain reads the request counters
 * and the pending flag that the signallers write.  After the threads are joined, a
 * last doSignalExternalSemaphores() and the drains before it must have delivered
 * exactly one signal per call that answered 1, to its index: none lost in the copy
 * into the grown table, none written into the freed one, none lost or repeated by a
 * drain that ran while it was being signalled.
 *
 * First, with the table at its largest, indices outside it (0, negative ones, ones past
 * its end, ones that wrap to a valid index when truncated to 32 bits, the extremes of
 * the 64-bit sqInt) must answer 0 and deliver nothing.
 *
 *   semtableTest [rounds [threads]]     defaults 300 and 2
 *
 * Exit status 0 when every round delivers every signal, 1 otherwise.  The sanitizers
 * report a race (TSan) or a use after free (ASan) on their own.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SEMTABLE_SOURCE
# define SEMTABLE_SOURCE "../../src/common/sqExternalSemaphores.c"
#endif
#include SEMTABLE_SOURCE

#define FirstSize 8
#define Grows 8
#define LastSize (FirstSize << Grows)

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

static long delivered[LastSize + 1];

sqInt
doSignalSemaphoreWithIndex(sqInt index)
{
	if (index < 1 || index > LastSize) {
		fprintf(stderr, "doSignalSemaphoreWithIndex(%ld): out of range\n", (long)index);
		exit(1);
	}
	delivered[index]++;
	return 0;
}

sqInt getExternalSemaphoreWithIndex(sqInt index) { return index; }
void doWaitSemaphore(sqInt semaphore) { (void)semaphore; }
void logAssert(const char *file, const char *function, int line, char *msg)
{
	fprintf(stderr, "assert failed: %s:%d %s: %s\n", file, line, function, msg);
	exit(1);
}

/* The signalling threads. */

static atomic_int stop;
static atomic_long progress, pendingSeen, drains;

typedef struct {
	long sent[LastSize + 1];
} Sender;

static void *
signaller(void *arg)
{
	Sender *s = arg;
	int i;

	while (!atomic_load(&stop))
		for (i = 1; i <= LastSize; i++)
			if (signalSemaphoreWithIndex(i)) {
				s->sent[i]++;
				atomic_fetch_add(&progress, 1);
			}
	return NULL;
}

/* Asks whether signals are pending, as the heartbeat and aio threads do. */
static void *
poller(void *arg)
{
	(void)arg;
	while (!atomic_load(&stop))
		if (isPendingSemaphores())
			atomic_fetch_add(&pendingSeen, 1);
	return NULL;
}

/* Empties the table between rounds, on the main thread, with no signaller running. */
static void
resetTable(void)
{
	free(signalRequests);
	signalRequests = 0;
	numSignalRequests = 0;
	ioSetMaxExtSemTableSize(FirstSize);
}

/* Indices outside the table answer 0 and deliver nothing.  Answers the number of
 * failures. */
static int
checkOutOfRange(void)
{
	static const sqInt indices[] = {
		0, -1, -2, -((sqInt)1 << 32) + 3, (sqInt)INT64_MIN, (sqInt)INT64_MIN + 1,
		LastSize + 1, LastSize + 2, ((sqInt)1 << 31) + 1, ((sqInt)1 << 32) + 1,
		((sqInt)1 << 32) + 5, ((sqInt)1 << 32) + LastSize, (sqInt)INT64_MAX
	};
	int k, i, failures = 0;

	resetTable();
	ioSetMaxExtSemTableSize(LastSize);
	memset(delivered, 0, sizeof delivered);
	for (k = 0; k < (int)(sizeof indices / sizeof indices[0]); k++) {
		sqInt answer = signalSemaphoreWithIndex(indices[k]);

		if (answer != 0) {
			fprintf(stderr, "signalSemaphoreWithIndex(%lld) answered %lld, not 0\n",
					(long long)indices[k], (long long)answer);
			failures++;
		}
	}
	doSignalExternalSemaphores(LastSize);
	for (i = 1; i <= LastSize; i++)
		if (delivered[i]) {
			fprintf(stderr, "out-of-range indices delivered %ld signals to index %d\n", delivered[i], i);
			failures++;
		}
	return failures;
}

/* Waits until the signallers have signalled a few more times, so that every grow
 * finds them inside signalSemaphoreWithIndex, and drains the requests meanwhile. */
static void
letThemSignal(void)
{
	long target = atomic_load(&progress) + 64;

	while (atomic_load(&progress) < target) {
		doSignalExternalSemaphores(ioGetMaxExtSemTableSize());
		atomic_fetch_add(&drains, 1);
	}
}

int
main(int argc, char **argv)
{
	int rounds = argc > 1 ? atoi(argv[1]) : 300;
	int nthreads = argc > 2 ? atoi(argv[2]) : 2;
	pthread_t *threads = calloc(nthreads, sizeof(pthread_t)), pollerThread;
	Sender *senders = calloc(nthreads, sizeof(Sender));
	long totalSent = 0;
	int round, t, g, i, bad = 0, outOfRange;

	if (!threads || !senders || rounds < 1 || nthreads < 1) {
		fprintf(stderr, "usage: %s [rounds [threads]]\n", argv[0]);
		return 2;
	}
	ioVMThread = ioCurrentOSThread();
	ioInitExternalSemaphores();
	bad = outOfRange = checkOutOfRange();

	for (round = 0; round < rounds && !bad; round++) {
		resetTable();
		memset(senders, 0, nthreads * sizeof(Sender));
		memset(delivered, 0, sizeof delivered);
		atomic_store(&stop, 0);
		for (t = 0; t < nthreads; t++)
			if (pthread_create(&threads[t], NULL, signaller, &senders[t])) {
				perror("pthread_create");
				return 2;
			}
		if (pthread_create(&pollerThread, NULL, poller, NULL)) {
			perror("pthread_create");
			return 2;
		}
		for (g = 1; g <= Grows; g++) {
			letThemSignal();
			ioSetMaxExtSemTableSize(FirstSize << g);
		}
		letThemSignal();
		atomic_store(&stop, 1);
		for (t = 0; t < nthreads; t++)
			pthread_join(threads[t], NULL);
		pthread_join(pollerThread, NULL);

		if (ioGetMaxExtSemTableSize() != LastSize) {
			fprintf(stderr, "round %d: table size %d, expected %d\n", round, ioGetMaxExtSemTableSize(), LastSize);
			bad = 1;
		}
		doSignalExternalSemaphores(LastSize);
		for (i = 1; i <= LastSize; i++) {
			long sent = 0;

			for (t = 0; t < nthreads; t++)
				sent += senders[t].sent[i];
			totalSent += sent;
			if (delivered[i] != sent) {
				if (bad < 10)
					fprintf(stderr, "round %d: index %d signalled %ld times, delivered %ld\n",
							round, i, sent, delivered[i]);
				bad++;
			}
		}
	}
	printf("semtableTest: %d rounds, %d signalling threads, %d grows each (%d to %d entries), %ld drains, %ld signals: %s\n",
			round, nthreads, Grows, FirstSize, LastSize, atomic_load(&drains), totalSent,
			outOfRange ? "OUT-OF-RANGE INDICES SIGNALLED" : bad ? "LOST OR MISPLACED SIGNALS" : "all delivered");
	return bad ? 1 : 0;
}
