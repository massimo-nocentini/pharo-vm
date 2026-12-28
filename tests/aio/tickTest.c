/* tickTest.c: the event check polls for i/o, at most once per heartbeat.
 *
 * Built and run by run.sh.  The call was lost once in a cleanup (fb97405dd), and nothing
 * failed: a busy image just got no i/o events any more.  So this program runs the real
 * chain: ioSynchronousCheckForEvents (sqTicker.c) and ioProcessEvents (utils.c), linked, and
 * the beat counter of heartbeat.c, included, with stubs for the rest of the VM.  No thread beats
 * here: the test calls heartbeat() itself, and sets the clock it reads.
 */

#include <errno.h>
#include <stdio.h>
#include <sys/time.h>

static long long testSeconds = 1000000;
static int
testGettimeofday(struct timeval *now, void *zone)
{
	(void)zone;
	now->tv_sec = testSeconds;
	now->tv_usec = 0;
	return 0;
}
#define gettimeofday testGettimeofday
#include HEARTBEAT_SOURCE
#undef gettimeofday

/* The VM functions these files call. */

static int polls;

long aioPoll(long microSeconds) { (void)microSeconds; polls++; return 0; }
void aioPollReady(void) { polls++; errno = EAGAIN; }	/* as reading an empty pipe does */

void forceInterruptCheckFromHeartbeat(void) {}
usqLong getNextWakeupUsecs(void) { return 0; }
void error(char *message) { fprintf(stderr, "%s\n", message); exit(1); }
Semaphore *platform_semaphore_new(int initialValue) { (void)initialValue; return NULL; }
void logMessage(int level, const char *file, const char *function, int line, ...)
{ (void)level; (void)file; (void)function; (void)line; }
void logMessageFromErrno(int level, const char *msg, const char *file, const char *function, int line)
{ (void)level; (void)msg; (void)file; (void)function; (void)line; }
void logAssert(const char *file, const char *function, int line, char *msg)
{ (void)file; (void)function; (void)line; (void)msg; }

/* only named by the rest of utils.c, which is linked whole */
const char *interpreterVersion = "";
char *__interpBuildInfo = "", *__cogitBuildInfo = "";
void *CStackPointer, *CFramePointer;
void (*ceCaptureCStackPointers)(void);
int isVMRunOnWorkerThread(void) { return 0; }
sqInt success(sqInt ok) { return ok; }
int vm_path_get_current_working_dir_into(char *path, size_t size) { (void)path; (void)size; return 0; }
void fillApplicationDirectory(char *path) { (void)path; }

static int anyFailed;

static void
expect(int expected, const char *what)
{
	int ok = polls == expected && errno == EBADF;

	if (errno != EBADF) printf("errno became %d: ", errno);
	printf("tick %s: %s (%d polls)\n", what, ok ? "ok" : "FAILED", polls);
	anyFailed |= !ok;
	polls = 0;
	errno = EBADF;
}

int
main(void)
{
	int i;

	ioInitTime();
	errno = EBADF;	/* of the running process: every check expects it untouched */
	heartbeat();
	ioSynchronousCheckForEvents();
	expect(1, "an event check polls");
	for (i = 0; i < 100; i++) ioSynchronousCheckForEvents();
	expect(0, "not again in the same beat");
	heartbeat();
	ioSynchronousCheckForEvents();
	expect(1, "the next beat polls");
	ioHeartbeatFrequency(1);
	heartbeat();
	ioSynchronousCheckForEvents();
	expect(1, "also after the statistics were reset");
	testSeconds -= 3600;
	for (i = 0; i < 10; i++) {
		heartbeat();
		ioSynchronousCheckForEvents();
	}
	expect(10, "also while the system clock is behind");
	return anyFailed;
}
