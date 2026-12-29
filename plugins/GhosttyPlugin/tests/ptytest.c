/* ptytest.c -- tests of the pseudo-terminals of the GhosttyPlugin's engine,
 * with real programs and without a VM (run-c-tests.sh, lane pty):
 *
 *   ptytest PTYCHILD [limit]
 *
 * PTYCHILD is ptychild.c, compiled.  Everything about the end of a program
 * runs twice, the second time without a descriptor that tells of it.  Then the
 * floods: programs that print without end, whose slowest pumps are printed;
 * with "limit" one over 25 ms of CPU fails, when three runs of the flood have
 * one (limit.h).  At the end no child, no descriptor and no memory may be left.
 *
 * The engine's files are compiled with malloc, calloc and realloc renamed, as
 * for enginetest.c. */

#ifdef __linux__
# define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "gvEngine.h"
#include "limit.h"
#include "pollhost.h"

static long checks, failures;
static const char *child;	/* the path of ptychild */
static const char *mode = "";

static void
check(int ok, int line, const char *format, ...)
{
	va_list args;

	checks++;
	if (ok) {
		return;
	}
	failures++;
	printf("ptytest.c:%d%s: ", line, mode);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}

#define CHECK(c) check(c, __LINE__, "%s", #c)
#define CHECKF(c, ...) check(c, __LINE__, __VA_ARGS__)

static long allocationsLeft = -1;	/* -1: no end */

static int
noMemory(void)
{
	if (allocationsLeft == 0) {
		return 1;
	}
	if (allocationsLeft > 0) {
		allocationsLeft--;
	}
	return 0;
}

void *gvTestMalloc(size_t n);
void *gvTestCalloc(size_t n, size_t m);
void *gvTestRealloc(void *p, size_t n);

void *gvTestMalloc(size_t n) { return noMemory() ? NULL : malloc(n); }
void *gvTestCalloc(size_t n, size_t m) { return noMemory() ? NULL : calloc(n, m); }
void *gvTestRealloc(void *p, size_t n) { return noMemory() ? NULL : realloc(p, n); }

static double
nowMs(void)
{
	return (double)gvNow() / 1e3;
}

static double
cpuMs(void)
{
	struct timespec t;

	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}


/*** The host ***/

static void hostSignal(int64_t semaphore) { pollhost_signal((long)semaphore); }
static void hostArm(int fd, int directions) { pollhost_arm(fd, gvReady, directions); }

static const gvHost host = {
	.seed = 1, .signal = hostSignal, .enable = pollhost_enable, .arm = hostArm, .disable = pollhost_disable
};


/*** A program in a terminal, and the loop of the image ***/

typedef struct {
	int64_t handle, terminalHandle;
	gvPty *pty;
	gvTerm *terminal;
	int columns, rows, semaphore;
	int code;		/* of the last pump */
	uint64_t bytes;
	long pumps;
	double slowest;		/* pump, ms of CPU */
} Session;

static int nextSemaphore = 1;

static int64_t
spawnIn(const char *directory, const char *path, const char *arguments, size_t argumentsSize, const char *environment, size_t environmentSize,
	int columns, int rows, int semaphore)
{
	const gvProgram program = {
		.path = (const uint8_t *)path, .pathSize = strlen(path),
		.arguments = (const uint8_t *)arguments, .argumentsSize = argumentsSize,
		.environment = (const uint8_t *)environment, .environmentSize = environmentSize,
		.directory = (const uint8_t *)directory, .directorySize = strlen(directory),
		.columns = columns, .rows = rows, .pixelWidth = 100000, .pixelHeight = rows * 16
	};

	return gvPtySpawn(&program, semaphore);
}

static void
openTerminal(Session *s, int columns, int rows)
{
	void *found = NULL;

	memset(s, 0, sizeof *s);
	s->columns = columns;
	s->rows = rows;
	s->semaphore = nextSemaphore++;
	s->code = -1;
	s->terminalHandle = gvTermNew(columns, rows, 8, 16, 10000000);
	if (gvFind(s->terminalHandle, GV_KIND_TERMINAL, &found) != 0) {
		printf("no terminal\n");
		exit(1);
	}
	s->terminal = found;
}

/* Up to eight arguments, of which the first is the program */
static void
start(Session *s, const char *const *argv)
{
	static const char environment[] = "PATH=/bin:/usr/bin\0FOO=bar baz";
	char arguments[2000];
	size_t n = 0;
	void *found = NULL;
	int i;

	for (i = 0; argv[i] != NULL; i++) {
		memcpy(arguments + n, argv[i], strlen(argv[i]) + 1);
		n += strlen(argv[i]) + 1;
	}
	s->handle = spawnIn("/usr", argv[0], arguments, n, environment, sizeof environment, s->columns, s->rows, s->semaphore);
	if (s->handle < 0 || gvFind(s->handle, GV_KIND_PTY, &found) != 0) {
		printf("%s does not start: %lld\n", argv[0], (long long)s->handle);
		exit(1);
	}
	s->pty = found;
}

#define START(s, ...) (openTerminal(s, 80, 24), start(s, (const char *const[]){ __VA_ARGS__, NULL }))
#define SHELL(s, script) START(s, "/bin/sh", "-c", script)

static int
pump(Session *s, int64_t budget)
{
	const double before = cpuMs();
	const int64_t answer = gvPtyPump(s->pty, s->terminal, budget);
	const double ms = cpuMs() - before;

	if (answer < 0) {
		s->code = (int)answer;
		return s->code;
	}
	s->slowest = ms > s->slowest ? ms : s->slowest;
	s->code = (int)(answer & 3);
	s->bytes += (uint64_t)(answer >> 2);
	s->pumps++;
	return s->code;
}

/* Pumps as the image does until the program has ended (answers 1) or ms are over */
static int
runFor(Session *s, double ms)
{
	const double end = nowMs() + ms;

	for (;;) {
		const int code = pump(s, 3000);
		double left = end - nowMs();

		if (code == GV_PUMP_END) {
			return 1;
		}
		if (left <= 0 || code < 0) {
			return 0;
		}
		if (code == GV_PUMP_RETRY && left > 100) {
			left = 100;
		}
		if (code != GV_PUMP_MORE) {
			pollhost_wait(s->semaphore, (int)left + 1);
		}
	}
}

/* The first row of the screen, without the spaces at its end */
static const char *
firstRow(Session *s)
{
	static char text[1000];
	static uint32_t color;
	uint32_t header[GV_HEADER_WORDS], *grid = calloc((size_t)s->columns * (size_t)s->rows, 16), *dirty = calloc((size_t)s->rows, 4);
	int i, n = 0;

	gvTermSetColors(s->terminal, ++color, 0);	/* (every row is dirty then) */
	CHECK(gvTermFrame(s->terminal, header, grid, (size_t)s->columns * (size_t)s->rows * 4, dirty, (size_t)s->rows, NULL, 0) >= 0);
	for (i = 0; i < s->columns && i < 999; i++) {
		text[i] = grid[i * 4] == 0 ? ' ' : (char)grid[i * 4];
		if (text[i] != ' ') {
			n = i + 1;
		}
	}
	text[n] = 0;
	free(grid);
	free(dirty);
	return text;
}

static void
expectRow(int line, Session *s, const char *expected)
{
	const char *row = firstRow(s);

	check(strcmp(row, expected) == 0, line, "the first row is '%s' and not '%s'", row, expected);
}
#define ROW(s, expected) expectRow(__LINE__, s, expected)

/* The status, once it is known, as the image waits for it after a close */
static int
statusWithin(Session *s, double ms)
{
	const double end = nowMs() + ms;
	int status;

	while ((status = gvPtyStatus(s->pty)) == GV_RUNNING && nowMs() < end) {
		pollhost_wait(s->semaphore, 20);
	}
	return status;
}

static void
finish(Session *s)
{
	CHECK(gvRelease(s->handle) == 0);
	CHECK(gvRelease(s->terminalHandle) == 0);
}

/* All that has to be over at the end of a test */
static void
nothingLeft(int line)
{
	const double end = nowMs() + 3000;

	while (gvChildren() != 0 && nowMs() < end) {
		pollhost_run(20);
	}
	check(gvChildren() == 0, line, "%u children are left", gvChildren());
	check(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD, line, "there is a child or a zombie");
	check(pollhost_enabled() == 0, line, "%d descriptors are enabled", pollhost_enabled());
	check(gvLive(GV_KIND_PTY) == 0 && gvLive(GV_KIND_TERMINAL) == 0, line, "a handle is left");
}
#define NOTHING_LEFT() nothingLeft(__LINE__)

static int
openDescriptors(void)
{
	int i, n = 0;

	for (i = 0; i < 4096; i++) {
		n += fcntl(i, F_GETFD) != -1;
	}
	return n;
}


/*** The end of a program; each of these also without an exit descriptor ***/

static void
testExit(void)
{
	Session s;
	double before = nowMs();
	int i;

	/* without output, and with some */
	SHELL(&s, "sleep 0.1; exit 3");
	CHECK(gvPtyStatus(s.pty) == GV_RUNNING);
	CHECK(runFor(&s, 3000));
	CHECKF(nowMs() - before < 1000, "the end was seen after %.0f ms", nowMs() - before);
	CHECK(s.bytes == 0 && s.pumps < 10);
	CHECK(gvPtyStatus(s.pty) == 3);
	CHECK(pump(&s, 3000) == GV_PUMP_END);
	finish(&s);

	SHELL(&s, "printf hello; exit 4");
	CHECK(runFor(&s, 3000));
	CHECK(s.bytes == 5 && gvPtyStatus(s.pty) == 4);
	ROW(&s, "hello");
	finish(&s);

	/* by a signal */
	SHELL(&s, "kill -TERM $$");
	CHECK(runFor(&s, 3000));
	CHECK(gvPtyStatus(s.pty) == 256 + SIGTERM);
	CHECK(gvPtySignal(s.pty, SIGTERM) == -ESRCH);
	finish(&s);

	/* The pump sees it first: a second look must not change the status, though
	 * the descriptor would be readable still */
	SHELL(&s, "exit 3");
	usleep(50000);
	CHECK(pump(&s, 3000) == GV_PUMP_END);
	for (i = 0; i < 5; i++) {
		pollhost_run(5);
		CHECK(gvPtyStatus(s.pty) == 3);
	}
	finish(&s);
	NOTHING_LEFT();
}

/* A background job holds the terminal: no hangup tells of the end */
static void
testBackgroundJob(void)
{
	Session s;
	double before = nowMs();
	siginfo_t info;
	int i;

	SHELL(&s, "(trap '' HUP; sleep 2) & sleep 0.1; exit 5");
	CHECK(runFor(&s, 1500));
	CHECKF(nowMs() - before < 1000, "the end was seen after %.0f ms", nowMs() - before);
	CHECK(gvPtyStatus(s.pty) == 5);
	finish(&s);

	/* Somebody asks for the status first: the process that waits has to hear of it */
	SHELL(&s, "(trap '' HUP; sleep 1) & sleep 0.1; exit 5");
	while (gvPtyPid(s.pty) > 0 && pump(&s, 3000) == GV_PUMP_MORE) {
	}
	/* (it has ended, and is still to be waited for) */
	CHECK(waitid(P_PID, (id_t)gvPtyPid(s.pty), &info, WEXITED | WNOWAIT) == 0);
	pollhost_signals(s.semaphore);
	CHECK(gvPtyStatus(s.pty) == 5);
	CHECK(pollhost_signals(s.semaphore) > 0);
	CHECK(pump(&s, 3000) == GV_PUMP_END);
	finish(&s);

	/* all that was written before the end is read, every time */
	for (i = 0; i < 300; i++) {
		SHELL(&s, "printf '%02000d%02000d%01000d' 1 2 3; (trap '' HUP; sleep 0.2) & exit 3");
		CHECK(runFor(&s, 3000));
		CHECKF(s.bytes == 5000 && gvPtyStatus(s.pty) == 3, "run %d: %llu bytes, status %d", i, (unsigned long long)s.bytes, gvPtyStatus(s.pty));
		finish(&s);
	}
	NOTHING_LEFT();
}

/* A hangup is not the end while the program lives */
static void
testOpensAgain(void)
{
	Session s;
	int retries = 0;
	const double end = nowMs() + 3000;

	START(&s, child, "again");
	while (pump(&s, 3000) != GV_PUMP_END && nowMs() < end) {
		if (s.code == GV_PUMP_RETRY) {
			if (retries++ < 2) {
				CHECK(gvPtyWrite(s.pty, (const uint8_t *)"k", 1) >= 0);
			}
		}
		if (s.code != GV_PUMP_MORE) {
			pollhost_wait(s.semaphore, 100);
		}
	}
	/* (1: it could not open it again, which is for the kernel to say; Linux lets it) */
#ifdef __APPLE__
	CHECKF(s.code == GV_PUMP_END && (gvPtyStatus(s.pty) == 6 || gvPtyStatus(s.pty) == 1), "code %d, status %d", s.code, gvPtyStatus(s.pty));
	printf("a terminal that its program closed: status %d, %d times RETRY\n", gvPtyStatus(s.pty), retries);
#else
	CHECKF(s.code == GV_PUMP_END && gvPtyStatus(s.pty) == 6, "code %d, status %d", s.code, gvPtyStatus(s.pty));
#endif
	CHECKF(retries >= 2 && retries < 20, "%d times RETRY", retries);
	finish(&s);
	NOTHING_LEFT();
}

static void
testClose(void)
{
	Session s;
	double before;
	int pid;

	SHELL(&s, "echo; cat");
	pump(&s, 3000);
	pid = gvPtyPid(s.pty);
	before = nowMs();
	gvPtyClose(s.pty);
	CHECKF(nowMs() - before < 100, "a close took %.1f ms", nowMs() - before);
	gvPtyClose(s.pty);
	CHECK(pump(&s, 3000) == GV_E_CLOSED);
	CHECK(gvPtyWrite(s.pty, (const uint8_t *)"a", 1) == GV_E_CLOSED);
	CHECK(gvPtyResize(s.pty, 10, 10, 0, 0) == GV_E_CLOSED);
	CHECK(gvPtyPid(s.pty) == pid);
	CHECK(statusWithin(&s, 2000) == 256 + SIGHUP);
	CHECKF(nowMs() - before < 500, "a hangup ended the program after %.0f ms", nowMs() - before);
	finish(&s);

	/* one that does not care needs a SIGKILL, with the terminal closed */
	START(&s, child, "stubborn");
	runFor(&s, 100);
	ROW(&s, "go");
	gvPtyClose(s.pty);
	CHECK(statusWithin(&s, 100) == GV_RUNNING);
	CHECK(gvPtySignal(s.pty, 0) == 0);
	CHECK(gvPtySignal(s.pty, 9999) == -EINVAL);
	CHECK(gvPtySignal(s.pty, SIGKILL) == 0);
	CHECK(statusWithin(&s, 2000) == 256 + SIGKILL);
	CHECK(gvPtySignal(s.pty, SIGKILL) == -ESRCH);
	finish(&s);
	NOTHING_LEFT();
}

/* Release does not wait: the program is reaped when it ends, and the
 * semaphore, which may be somebody else's by then, is left alone */
static void
testRelease(void)
{
	Session s, other;

	SHELL(&s, "trap '' HUP; sleep 0.2");
	pump(&s, 3000);
	usleep(50000);
	CHECK(gvChildren() == 1);
	finish(&s);
	pollhost_signals(s.semaphore);
	CHECK(gvFind(s.handle, GV_KIND_PTY, (void **)&s.pty) == GV_E_NOTFOUND);
	CHECK(gvLive(GV_KIND_PTY) == 0 && gvChildren() == 1);
	/* (by the descriptor, or by the next that is asked for) */
	usleep(300000);
	pollhost_run(0);
	SHELL(&other, "sleep 5");
	CHECK(gvChildren() == 1);
	CHECK(pollhost_signals(s.semaphore) == 0);
	CHECK(gvPtySignal(other.pty, SIGTERM) == 0);
	CHECK(statusWithin(&other, 2000) == 256 + SIGTERM);
	finish(&other);

	/* and all at once */
	SHELL(&s, "cat");
	SHELL(&other, "cat");
	CHECK(gvReleaseAll() == 4);
	NOTHING_LEFT();
	CHECK(pollhost_signals(s.semaphore) == 0 && pollhost_signals(other.semaphore) == 0);
}

/* Somebody else waits for the child */
static void
testReapedByOthers(void)
{
	Session s;

	SHELL(&s, "exit 3");
	CHECK(waitpid(gvPtyPid(s.pty), NULL, 0) == gvPtyPid(s.pty));
	CHECK(runFor(&s, 2000));
	CHECK(gvPtyStatus(s.pty) == -1);
	CHECK(gvPtySignal(s.pty, SIGTERM) == -ESRCH);
	finish(&s);
	signal(SIGCHLD, SIG_IGN);
	SHELL(&s, "sleep 0.1; exit 3");
	CHECK(runFor(&s, 2000));
	CHECK(gvPtyStatus(s.pty) == -1);
	finish(&s);
	signal(SIGCHLD, SIG_DFL);
	NOTHING_LEFT();
}

/* A program that is traced by its parent answers waitpid when a signal stops
 * it: it has not ended, and can still be killed */
static void
testTraced(void)
{
#ifdef __linux__
	Session s;

	START(&s, child, "traced");
	CHECK(!runFor(&s, 200));
	ROW(&s, "go");
	CHECK(gvPtyStatus(s.pty) == GV_RUNNING);
	CHECK(gvPtySignal(s.pty, 0) == 0);
	gvPtyClose(s.pty);
	CHECK(statusWithin(&s, 100) == GV_RUNNING);
	CHECK(gvPtySignal(s.pty, SIGKILL) == 0);
	CHECK(statusWithin(&s, 2000) == 256 + SIGKILL);
	finish(&s);
	NOTHING_LEFT();
#endif
}

static void
testEnds(void)
{
	testExit();
	testBackgroundJob();
	testOpensAgain();
	testClose();
	testRelease();
	testReapedByOthers();
	testTraced();
}

/* An event that is none, as when a debugger has the child: the exit
 * descriptor is given up, and the end is seen without it */
static void
testSpuriousEvents(void)
{
	Session s;

	SHELL(&s, "(trap '' HUP; sleep 1) & sleep 0.3; exit 5");
	while (pump(&s, 3000) == GV_PUMP_MORE) {
	}
	CHECK(s.code == GV_PUMP_WAIT && pollhost_enabled() == 2);
	pollhost_pretend();
	CHECK(pollhost_signals(s.semaphore) > 0);
	CHECK(pollhost_enabled() == 1);
	CHECK(pump(&s, 3000) == GV_PUMP_RETRY);
	CHECK(runFor(&s, 2000) && gvPtyStatus(s.pty) == 5);
	finish(&s);
	NOTHING_LEFT();
}


/*** The start ***/

static void
testInheritsNothing(void)
{
	Session s;
	sigset_t all, old;
	int descriptors[40], i;

	/* a parent that ignores signals, blocks them and has files that stay open at an exec */
	signal(SIGINT, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGHUP, SIG_IGN);
	sigfillset(&all);
	sigprocmask(SIG_BLOCK, &all, &old);
	for (i = 0; i < 40; i++) {
		descriptors[i] = open("/dev/null", O_RDONLY);
	}
	START(&s, child, "inspect", "/usr", "80", "24", "bar baz");
	sigprocmask(SIG_SETMASK, &old, NULL);
	signal(SIGINT, SIG_DFL);
	signal(SIGPIPE, SIG_DFL);
	signal(SIGHUP, SIG_DFL);
	for (i = 0; i < 40; i++) {
		close(descriptors[i]);
	}
	CHECK(runFor(&s, 3000));
	CHECK(gvPtyStatus(s.pty) == 0);
	ROW(&s, "inspected: good");
	finish(&s);
	NOTHING_LEFT();
}

/* of gvPtySpawn; on macOS also the list of our descriptors, for the fork */
#ifdef __APPLE__
# define ALLOCATIONS 9
#else
# define ALLOCATIONS 8
#endif

static int64_t
tryToStart(const char *directory, const char *path, size_t size)
{
	char *arguments = malloc(size);
	int64_t answer;

	memset(arguments, 'x', size);
	arguments[size - 1] = 0;
	answer = spawnIn(directory, path, arguments, size, "", 0, 80, 24, 1);
	free(arguments);
	return answer;
}

#define FAILURE(stage, code) (-(int64_t)((stage) << 16 | (code)))

static void
testFailures(void)
{
	const int before = openDescriptors();
	char plain[] = "/tmp/ptytest.XXXXXX";
	struct rlimit limit, low;
	int64_t h;
	long k;
	int fd = mkstemp(plain), i;

	if (write(fd, "echo hi\n", 8) != 8) {
		exit(1);
	}
	close(fd);
	for (i = 0; i < 20; i++) {
		CHECK(tryToStart("/", "/no/such", 2) == FAILURE(GV_STAGE_PROGRAM, ENOENT));
		CHECK(tryToStart("/", plain, 2) == FAILURE(GV_STAGE_PROGRAM, EACCES));
		CHECK(tryToStart("/", "/usr", 2) == FAILURE(GV_STAGE_PROGRAM, EACCES));
		CHECK(tryToStart("/no/such", "/bin/sh", 2) == FAILURE(GV_STAGE_DIRECTORY, ENOENT));
		CHECK(tryToStart("/dev/null", "/bin/sh", 2) == FAILURE(GV_STAGE_DIRECTORY, ENOTDIR));
	}
	chmod(plain, 0755);
	CHECK(tryToStart("/", plain, 2) == FAILURE(GV_STAGE_PROGRAM, ENOEXEC));
	unlink(plain);
	CHECK(tryToStart("/", "/bin/sh", 5000000) == FAILURE(GV_STAGE_PROGRAM, E2BIG));

	/* no more descriptors */
	getrlimit(RLIMIT_NOFILE, &limit);
	low = limit;
	low.rlim_cur = 3;
	setrlimit(RLIMIT_NOFILE, &low);
	h = tryToStart("/", "/bin/sh", 2);
	setrlimit(RLIMIT_NOFILE, &limit);
	CHECKF(h == FAILURE(GV_STAGE_PTY, EMFILE), "without descriptors: %lld", (long long)h);
	CHECK(gvLive(GV_KIND_PTY) == 0);

	/* memory ends at each of its allocations: none is left (AddressSanitizer),
	 * and no program runs */
	gvReleaseAll();
	for (k = 0;; k++) {
		allocationsLeft = k;
		h = tryToStart("/", "/usr/bin/true", 2);
		allocationsLeft = -1;
		if (h != GV_E_NOMEM) {
			break;
		}
		CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
	}
	CHECKF(h > 0 && k == ALLOCATIONS, "%ld allocations, then %lld", k, (long long)h);
	CHECK(gvRelease(h) == 0);
	NOTHING_LEFT();
	CHECKF(openDescriptors() == before, "%d descriptors, and %d before", openDescriptors(), before);
}

static void
testManyPtys(void)
{
	static int64_t h[GV_MAX_PTYS];
	struct rlimit limit;
	int i;

	getrlimit(RLIMIT_NOFILE, &limit);
	limit.rlim_cur = limit.rlim_max == RLIM_INFINITY || limit.rlim_max > 2048 ? 2048 : limit.rlim_max;
	setrlimit(RLIMIT_NOFILE, &limit);
	for (i = 0; i < GV_MAX_PTYS; i++) {
		h[i] = tryToStart("/", "/bin/cat", 2);
		CHECKF(h[i] > 0, "the start of %d: %lld", i, (long long)h[i]);
	}
	CHECK(gvLive(GV_KIND_PTY) == GV_MAX_PTYS);
	CHECK(tryToStart("/", "/bin/cat", 2) == GV_E_LIMIT);
	CHECK(gvRelease(h[7]) == 0);
	h[7] = tryToStart("/", "/bin/cat", 2);
	CHECK(h[7] > 0);
	CHECK(gvReleaseAll() == GV_MAX_PTYS);
	NOTHING_LEFT();
	pollhost_signals(1);
}


/*** Traffic ***/

static void
testTraffic(void)
{
	static uint8_t pattern[200000];
	Session s;
	double before;
	int64_t queued;
	size_t i;
	uint8_t keys[] = "ab";

	/* much output: nothing is lost, no pump takes long */
	before = nowMs();
	SHELL(&s, "head -c 20000000 /dev/zero; exit 3");
	CHECK(runFor(&s, 20000));
	CHECKF(s.bytes == 20000000 && gvPtyStatus(s.pty) == 3, "%llu bytes", (unsigned long long)s.bytes);
	printf("20 MB of output: %.0f ms, %ld pumps, the slowest %.2f ms\n", nowMs() - before, s.pumps, s.slowest);
	finish(&s);

	/* a paste to a program that reads late, and a reply that must not fall into it */
	for (i = 0; i < sizeof pattern; i++) {
		pattern[i] = (uint8_t)(i % 251);
	}
	START(&s, child, "late", "200000");
	while (s.bytes < 2) {
		runFor(&s, 5);
	}
	queued = gvPtyWrite(s.pty, pattern, sizeof pattern);
	CHECKF(queued > 0 && queued < (int64_t)sizeof pattern, "%lld bytes wait", (long long)queued);
	CHECK(runFor(&s, 5000));
	ROW(&s, "read 200006, wrong 0");
	finish(&s);

	/* keys, and the report of a resize that the program asked for */
	START(&s, child, "hex", "21");
	CHECK(gvFeed(s.terminal, (const uint8_t *)"\033[?2048h", 8, INT64_MAX) == 8);
	gvTermForgetReplies(s.terminal, 0);
	runFor(&s, 50);
	CHECK(gvPtyWrite(s.pty, keys, 2) == 0);
	CHECK(gvPtyWrite(s.pty, keys, 0) == 0);
	CHECK(gvTermResize(s.terminal, 80, 20, 10, 20) == 0);
	CHECK(runFor(&s, 2000));
	s.rows = 20;
	ROW(&s, "go 61621b5b34383b32303b38303b3430303b38303074");	/* ESC [ 48 ; 20 ; 80 ; 400 ; 800 t */
	finish(&s);

	START(&s, child, "winch");
	runFor(&s, 100);
	CHECK(gvPtyResize(s.pty, 100, 30, 800, 100000) == 0);
	CHECK(runFor(&s, 2000) && gvPtyStatus(s.pty) == 4);
	ROW(&s, "go 100 30 800 65535");
	finish(&s);

	/* a program that has ended takes nothing more */
	SHELL(&s, "exit 1");
	usleep(50000);
	CHECK(gvPtyWrite(s.pty, pattern, sizeof pattern) == 0);
	finish(&s);
	NOTHING_LEFT();
}

/* Ctrl-C drops the input before it, as in the kernel, but only where the
 * kernel would: the modes are those of the program */
static void
testInterrupt(void)
{
	static uint8_t lines[20000];
	Session s;
	size_t i;

	for (i = 0; i < sizeof lines; i++) {
		lines[i] = i % 80 == 79 ? '\r' : 'a';
	}
	/* more than the kernel takes, and then a Ctrl-C with text around it */
	SHELL(&s, "stty -echo; trap 'n=1' INT; printf go; while [ -z \"$n\" ]; do sleep 0.01; done; read -r x; printf '\\r%s' \"$x\"; exit 4");
	while (s.bytes < 2) {
		runFor(&s, 5);
	}
	CHECK(gvPtyWrite(s.pty, lines, sizeof lines) > 0);
	CHECK(gvPtyWrite(s.pty, (const uint8_t *)"before\003after\r", 13) == 0);
	CHECK(runFor(&s, 3000) && gvPtyStatus(s.pty) == 4);
	ROW(&s, "after");
	finish(&s);

	/* after a Ctrl-V it is a character of the line */
	SHELL(&s, "stty -echo; printf go; read -r x; printf '\\r'; printf %s \"$x\" | od -An -tx1 | tr -d ' '; exit 4");
	while (s.bytes < 2) {
		runFor(&s, 5);
	}
	CHECK(gvPtyWrite(s.pty, (const uint8_t *)"ab\026", 3) == 0);
	CHECK(gvPtyWrite(s.pty, (const uint8_t *)"\003c\026\032\r", 5) == 0);
	CHECK(runFor(&s, 3000) && gvPtyStatus(s.pty) == 4);
	ROW(&s, "616203631a");
	finish(&s);

	/* a program can ask that nothing is forgotten */
	SHELL(&s, "stty -echo noflsh; trap 'n=1' INT; printf go; while [ -z \"$n\" ]; do sleep 0.01; done; read -r x; printf '\\r%s' \"$x\"; exit 4");
	while (s.bytes < 2) {
		runFor(&s, 5);
	}
	CHECK(gvPtyWrite(s.pty, (const uint8_t *)"kept\r", 5) == 0);
	CHECK(gvPtyWrite(s.pty, (const uint8_t *)"\003", 1) == 0);
	CHECK(runFor(&s, 3000) && gvPtyStatus(s.pty) == 4);
	ROW(&s, "kept");
	finish(&s);

	/* and in raw mode it is a byte */
	START(&s, child, "hex", "4");
	while (s.bytes < 2) {
		runFor(&s, 5);
	}
	CHECK(gvPtyWrite(s.pty, (const uint8_t *)"ab\003c", 4) == 0);
	CHECK(runFor(&s, 2000));
	ROW(&s, "go 61620363");
	finish(&s);
	NOTHING_LEFT();
}

/* The limits of what waits for a program that does not read */
static void
testQueue(void)
{
	const size_t most = GV_MAX_QUEUE - GV_MAX_REPLY;
	uint8_t *big = calloc(1, most + 1);
	Session s;
	uint64_t dropped;
	int64_t queued;
	int i;

	START(&s, child, "stubborn");
	runFor(&s, 50);
	/* memory that ends: nothing is queued, nothing sent */
	allocationsLeft = 0;
	CHECK(gvPtyWrite(s.pty, big, 100000) == GV_E_NOMEM);
	allocationsLeft = -1;
	CHECK(gvPtyWrite(s.pty, big, 0) == 0);
	CHECK(gvPtyWrite(s.pty, big, most + 1) == GV_E_LIMIT);
	/* (in canonical mode the kernel takes, and drops, what makes no line) */
	gvPtyClose(s.pty);
	gvPtySignal(s.pty, SIGKILL);
	CHECK(statusWithin(&s, 2000) == 256 + SIGKILL);
	finish(&s);

	START(&s, child, "rawqueries");
	dropped = gvRepliesDropped();
	runFor(&s, 1000);
	CHECKF(gvRepliesDropped() > dropped + 1000, "%llu replies are dropped", (unsigned long long)(gvRepliesDropped() - dropped));
	queued = gvPtyWrite(s.pty, (const uint8_t *)"k", 1);
	CHECKF(queued > GV_MAX_REPLY / 2 && queued <= GV_MAX_REPLY + 1, "%lld bytes wait", (long long)queued);
	queued = gvPtyWrite(s.pty, big, most - (size_t)queued);
	CHECKF(queued == (int64_t)most, "%lld bytes wait", (long long)queued);
	CHECK(gvPtyWrite(s.pty, big, 1) == GV_E_LIMIT);
	for (i = 0; i < 2; i++) {
		const uint64_t end = s.bytes + 1000;
		int turns = 0;

		/* (WAIT too: the kernel of macOS holds little output) */
		allocationsLeft = i == 0 ? -1 : 0;	/* a reply without memory: dropped, no failure */
		while (s.bytes < end && turns++ < 1000 && (pump(&s, 3000) == GV_PUMP_MORE || s.code == GV_PUMP_WAIT)) {
			usleep(100);
		}
		allocationsLeft = -1;
		CHECKF(s.bytes >= end, "code %d after %d turns", s.code, turns);
	}
	/* a full queue does not keep out a Ctrl-C, and is gone after it */
	queued = gvPtyWrite(s.pty, (const uint8_t *)"\003", 1);
	CHECKF(queued == 0, "%lld bytes wait after Ctrl-C", (long long)queued);
	CHECK(statusWithin(&s, 2000) == 256 + SIGINT);
	finish(&s);

	START(&s, child, "rawqueries");
	runFor(&s, 100);
	gvPtyClose(s.pty);
	CHECK(statusWithin(&s, 2000) == 256 + SIGHUP);
	finish(&s);
	free(big);
	NOTHING_LEFT();
}


/*** fork(), and the end of the engine ***/

static void
testFork(void)
{
	Session s, released;
	double before;
	int status;
	pid_t copy;

	SHELL(&released, "trap '' HUP; sleep 0.5");
	runFor(&released, 50);
	finish(&released);
	SHELL(&s, "cat");
	runFor(&s, 50);
	copy = fork();
	if (copy == 0) {	/* knows no handle, watches nothing, and lives for a while */
		void *found;
		int bad = 0;

#ifdef __APPLE__
		pollhost_forget();
#endif
		bad |= gvFind(s.handle, GV_KIND_PTY, &found) != GV_E_NOTFOUND;
		bad |= (gvFind(s.terminalHandle, GV_KIND_TERMINAL, &found) != GV_E_NOTFOUND) << 1;
		bad |= (gvLive(GV_KIND_PTY) != 0 || gvLive(GV_KIND_TERMINAL) != 0) << 2;
		bad |= (gvChildren() != 0) << 3;
		bad |= (pollhost_enabled() != 0) << 4;
		bad |= (pollhost_mistakes() != 0) << 5;
		{	/* and can start programs of its own */
			Session own;

			SHELL(&own, "printf own; exit 7");
			bad |= (!runFor(&own, 2000) || gvPtyStatus(own.pty) != 7 || own.bytes != 3) << 6;
			finish(&own);
		}
		usleep(1500000);
		_exit(bad);
	}
	CHECK(copy > 0);
	usleep(100000);
	CHECK(gvPtyStatus(s.pty) == GV_RUNNING);	/* the copy has not hurt it */
	before = nowMs();
	gvPtyClose(s.pty);
	CHECK(statusWithin(&s, 1200) == 256 + SIGHUP);
	CHECKF(nowMs() - before < 500, "with a copy alive a close ends the program after %.0f ms", nowMs() - before);
	finish(&s);
	CHECK(waitpid(copy, &status, 0) == copy);
	CHECKF(status == 0, "the copy ended with %x", status);
	NOTHING_LEFT();
}

static void
testShutdown(void)
{
	Session s;
	int pid, stays;

	START(&s, child, "stubborn");
	runFor(&s, 100);
	pid = gvPtyPid(s.pty);
	CHECK(gvRelease(s.handle) == 0);
	SHELL(&s, "cat");
	stays = gvEngineShutdown() == 0;
#ifdef __GLIBC__
	CHECK(!stays);
#else
	CHECK(stays);
	gvReleaseAll();
	gvPtyForgetReleased();
#endif
	CHECK(pollhost_enabled() == 0 && gvChildren() == 0 && gvLive(GV_KIND_PTY) == 0);
	CHECK(kill(pid, SIGKILL) == 0 && waitpid(pid, NULL, 0) == pid);
	while (waitpid(-1, NULL, 0) > 0) {
	}
	NOTHING_LEFT();
}


/*** Floods ***/

static uint8_t *history;
static size_t historySize;

/* 600,000 cells of coloured text: with it a switch of the width is slowest */
static void
makeHistory(void)
{
	int i;

	history = malloc(40000000);
	for (i = 0; i < 600000; i++) {
		historySize += (size_t)(i % 7
			? sprintf((char *)history + historySize, "\033[38;2;%d;%d;%dm%d", i & 255, i >> 8 & 255, i >> 3 & 255, i)
			: sprintf((char *)history + historySize, "\033[48;5;%dme\xcc\x81\xe4\xbd\xa0", i & 255));
	}
}

static void
floodStart(Session *s, int columns, int rows, const char *const *argv)
{
	openTerminal(s, columns, rows);
	CHECK(gvFeed(s->terminal, history, historySize, INT64_MAX) == historySize);
	start(s, argv);
}

/* The longest pump with the budget of the image, and with one so short that
 * little more than one slice is left; then Ctrl-C (which a program in raw mode
 * would have to read), or a close.  What was typed before, if anything, fills
 * the kernel's buffer: alone, or with the replies after it.  Answers the
 * longest pump of all, and in *after how long after that the program ended. */
static double
floodOnce(const char *name, int columns, int rows, const char *const *argv, double ms, int interrupt, const char *typed, double *after)
{
	Session s;
	double slowest, shortest, wall = 0, begun, end, stopped, ended, drained, longest;
	uint64_t bytes, rest;
	long long queued = 0;

	floodStart(&s, columns, rows, argv);
	begun = cpuMs();
	while (cpuMs() - begun < ms) {
		const double before = nowMs();

		pump(&s, 3000);
		if (typed != NULL && s.bytes > 10000) {
			CHECK(gvPtyWrite(s.pty, (const uint8_t *)typed, strlen(typed)) >= 0);
			typed = NULL;
		}
		wall = nowMs() - before > wall ? nowMs() - before : wall;
		if (s.code != GV_PUMP_MORE) {
			pollhost_wait(s.semaphore, 100);
		}
	}
	bytes = s.bytes;
	slowest = s.slowest;
	s.slowest = 0;
	begun = cpuMs();
	while (cpuMs() - begun < ms / 2) {
		if (pump(&s, 100) != GV_PUMP_MORE) {
			pollhost_wait(s.semaphore, 100);
		}
	}
	shortest = s.slowest;
	stopped = nowMs();
	if (interrupt) {
		queued = gvPtyWrite(s.pty, (const uint8_t *)"\003", 1);
	} else {
		gvPtyClose(s.pty);
	}
	end = nowMs();
	for (begun = end; gvPtyStatus(s.pty) == GV_RUNNING && nowMs() - begun < 3000;) {
		if (interrupt) {
			pump(&s, 3000);
		}
		pollhost_run(0);
	}
	ended = nowMs() - stopped;
	/* Ctrl-C does not flush the 4 KB that Linux keeps in the master's line
	 * discipline (seen: 4097 bytes, whatever the program); we add OUTPUT_SIZE */
	rest = s.bytes;
	while (interrupt && s.code != GV_PUMP_END && nowMs() - stopped < 1000) {
		pump(&s, 3000);
	}
	drained = nowMs() - stopped;
	rest = s.bytes - rest;
	printf("flood %-34s %8.3f MB/s, slowest pump %6.2f ms (%6.2f of the clock), with 0.1 ms %6.2f ms; %s in %.1f ms, the end after %.1f ms, END after %s%llu more bytes, %.1f ms\n",
		name, (double)bytes / 1e3 / ms, slowest, wall, shortest, interrupt ? "Ctrl-C" : "closed", end - stopped, ended,
		s.code == GV_PUMP_END || !interrupt ? "" : "more than ", (unsigned long long)rest, drained);
	CHECKF(gvPtyStatus(s.pty) == 256 + (interrupt ? SIGINT : SIGHUP), "%s: the status is %d, %lld bytes waited", name, gvPtyStatus(s.pty), queued);
	*after = ended;
	/* (the replies that still waited are echoed, an ESC as two characters: seen
	 * 22 KB, and nothing else in it) */
	CHECKF(rest <= 3 * 4096 + (strstr(name, "queries") != NULL ? 2 * GV_MAX_REPLY : 0), "%s: %llu bytes were fed after the program had ended", name, (unsigned long long)rest);
	gvPtyClose(s.pty);
	longest = slowest > s.slowest ? slowest : s.slowest;
	finish(&s);
	return longest;
}

/* macOS keeps a program that was killed until its last output is read, which
 * takes 360 to 600 ms where a line feed is slowest (640 x 180); Linux does not */
#ifdef __APPLE__
# define END_LIMIT 1000
#else
# define END_LIMIT 500
#endif

static void
flood(const char *name, int columns, int rows, const char *const *argv, double ms, int limited, int interrupt, const char *typed)
{
	double longest, after;
	int misses = 0, late = 0;

	do {
		longest = floodOnce(name, columns, rows, argv, ms, interrupt, typed, &after);
	} while (limited && (againAfter(longest, 25, name, &misses) | againAfter(after, END_LIMIT, name, &late)));
	CHECKF(misses < LIMIT_RUNS, "%s: a pump over 25 ms in each of %d runs", name, LIMIT_RUNS);
	CHECKF(late < LIMIT_RUNS, "%s: the end came over %d ms after Ctrl-C or the close in each of %d runs", name, END_LIMIT, LIMIT_RUNS);
}

/* Several at a time, in turn.  Answers the longest pump. */
static double
floodFourOnce(double ms)
{
	static const char *const programs[4] = { "colours", "repeat", "columns", "queries" };
	Session s[4];
	double begun, slowest = 0;
	int i;

	for (i = 0; i < 4; i++) {
		floodStart(&s[i], 120, 40, (const char *const[]){ child, programs[i], NULL });
	}
	for (begun = cpuMs(); cpuMs() - begun < ms;) {
		for (i = 0; i < 4; i++) {
			pump(&s[i], 3000);
		}
	}
	for (i = 0; i < 4; i++) {
		slowest = s[i].slowest > slowest ? s[i].slowest : slowest;
		finish(&s[i]);
	}
	printf("flood, four at a time: slowest pump %.2f ms\n", slowest);
	return slowest;
}

static void
floodFour(double ms, int limited)
{
	double slowest;
	int misses = 0;

	do {
		slowest = floodFourOnce(ms);
	} while (limited && againAfter(slowest, 25, "four floods", &misses));
	CHECKF(misses < LIMIT_RUNS, "four floods: a pump over 25 ms in each of %d runs", LIMIT_RUNS);
}

static void
testFloods(int limited)
{
	const double ms = limited ? 600 : 100;
	static char lines[200001];
	size_t i;

	for (i = 0; i < sizeof lines - 1; i++) {
		lines[i] = i % 80 == 79 ? '\r' : 'a';
	}
	makeHistory();
#define FLOOD(name, columns, rows, interrupt, ...) \
	flood(name, columns, rows, (const char *const[]){ __VA_ARGS__, NULL }, ms, limited, interrupt, NULL)
#define FLOOD_TYPED(name, typed, ...) \
	flood(name, 120, 40, (const char *const[]){ __VA_ARGS__, NULL }, ms, limited, 1, typed)
	FLOOD("yes", 120, 40, 1, "/usr/bin/yes");
	FLOOD("cat /dev/urandom", 120, 40, 1, "/bin/cat", "/dev/urandom");
	FLOOD("colours and clears", 120, 40, 1, child, "colours");
	FLOOD("the same, 2 bytes at a time", 120, 40, 1, child, "two");
	FLOOD("repeat 65535", 120, 40, 1, child, "repeat");
	FLOOD("full reset", 120, 40, 1, child, "reset");
	FLOOD("80/132 columns", 120, 40, 1, child, "columns");
	FLOOD("queries", 120, 40, 1, child, "queries");
	FLOOD("queries, raw", 120, 40, 0, child, "rawqueries");
	FLOOD("LF, margins, clusters", 120, 40, 1, child, "lines", "120", "40");
	FLOOD("LF, margins, clusters, 480x135", 480, 135, 1, child, "lines", "480", "135");
	FLOOD("LF, margins, clusters, 640x180", 640, 180, 1, child, "lines", "640", "180");
	/* many code points in a cell: 40 of them took 0.8 to 1.2 s in one pump */
	FLOOD("40 accents", 120, 40, 1, child, "accents", "40");
	FLOOD("40 accents, 80x24", 80, 24, 1, child, "accents", "40");
	FLOOD("40 accents, 480x135", 480, 135, 1, child, "accents", "40");
	FLOOD("40 accents, 640x180", 640, 180, 1, child, "accents", "40");
	FLOOD("10 accents, 480x135", 480, 135, 1, child, "accents", "10");
	FLOOD("an endless family", 120, 40, 1, child, "family");
	FLOOD("an endless family, 480x135", 480, 135, 1, child, "family");
	FLOOD("yes, closed", 120, 40, 0, "/usr/bin/yes");
	/* the kernel does not look at a Ctrl-C behind a line that nobody reads */
	FLOOD_TYPED("Enter, cat /dev/urandom", "\r", "/bin/cat", "/dev/urandom");
	FLOOD_TYPED("Enter, queries", "\r", child, "queries");
	FLOOD_TYPED("200 KB of lines, yes", lines, "/usr/bin/yes");
	floodFour(ms, limited);
	free(history);
	NOTHING_LEFT();
}

int
main(int argc, char **argv)
{
	int before;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 2 || (child = realpath(argv[1], NULL)) == NULL) {
		printf("usage: ptytest PTYCHILD [limit]\n");
		return 2;
	}
	gvEngineInit(&host);
	before = openDescriptors();
	testEnds();
	setenv("PHARO_GHOSTTY_NO_PIDFD", "1", 1);
	mode = " (no exit descriptor)";
	testEnds();
	mode = "";
	unsetenv("PHARO_GHOSTTY_NO_PIDFD");
	testSpuriousEvents();
	testInheritsNothing();
	testFailures();
	testManyPtys();
	testTraffic();
	testInterrupt();
	testQueue();
	testFork();
	testShutdown();
	testFloods(argc > 2 && strcmp(argv[2], "limit") == 0);
	CHECKF(openDescriptors() == before, "%d descriptors are open, and %d were", openDescriptors(), before);
	CHECK(pollhost_mistakes() == 0);
	gvReleaseAll();
	free((void *)(uintptr_t)child);
	printf("ptytest: %ld checks, %ld failures\n", checks, failures);
	return failures != 0;
}
