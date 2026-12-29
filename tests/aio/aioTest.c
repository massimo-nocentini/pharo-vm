/* aioTest.c: what aio delivers, and when.
 *
 * Built and run by run.sh, under AddressSanitizer and UndefinedBehaviorSanitizer.  It
 * compiles src/unix/aio.c into itself (src/osx/aioOSX.c on macOS and FreeBSD; or the
 * file AIO_SOURCE), with stubs for the few VM functions that file calls, so it needs no
 * VM, image or configured build.
 *
 *   aioTest [CASE]...     default: every case
 *
 * Each case runs in a process of its own, so that one that hangs, crashes or is ended
 * by a signal fails alone.  Exit status 0 when every case passes, 1 otherwise.
 */

#ifndef _GNU_SOURCE
# define _GNU_SOURCE	/* before the first system header, also on aio.c's behalf */
#endif

#include AIO_SOURCE

#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>

/* The VM functions that aio.c calls. */

static int aioPolls;	/* every aioPoll that looks at the descriptors passes here */

void heartbeat_poll_enter(long microSeconds) { (void)microSeconds; aioPolls++; }
void heartbeat_poll_exit(long microSeconds) { (void)microSeconds; }
int isPendingSemaphores() { return 0; }
sqInt forceInterruptCheck(void) { return 0; }
void logMessage(int level, const char *file, const char *function, int line, ...)
{ (void)level; (void)file; (void)function; (void)line; }
void logMessageFromErrno(int level, const char *msg, const char *file, const char *function, int line)
{ (void)level; (void)msg; (void)file; (void)function; (void)line; }

#if !AIO_HAS_POLL_READY	/* run.sh --source with an aio.c from before it */
static void aioPollReady(void) {}
#endif

/* The checks. */

#define check(EXPRESSION) \
	do { if (!(EXPRESSION)) { printf("line %d: %s: ", __LINE__, #EXPRESSION); return 0; } } while (0)

#define must(EXPRESSION) \
	do { if (!(EXPRESSION)) { printf("line %d: cannot set up: %s: %s: ", __LINE__, #EXPRESSION, strerror(errno)); return 0; } } while (0)

/* The handlers count their calls, per direction. */

typedef struct { int reads, writes, errors; sqInt lastFd; } Calls;

static void
count(sqInt fd, void *clientData, int flag)
{
	Calls *calls = clientData;

	if (flag & AIO_R) calls->reads++;
	if (flag & AIO_W) calls->writes++;
	if (flag & AIO_X) calls->errors++;
	calls->lastFd = fd;
}

/* two handlers, to see which one is called */
static Calls readerCalls, writerCalls;
static void reader(sqInt fd, void *clientData, int flag) { (void)clientData; count(fd, &readerCalls, flag); }
static void writer(sqInt fd, void *clientData, int flag) { (void)clientData; count(fd, &writerCalls, flag); }

static int rearm = 1;
static void rearmingWriter(sqInt fd, void *clientData, int flag) { count(fd, clientData, flag); if (rearm) aioHandle(fd, rearmingWriter, AIO_WX); }
static void fillingWriter(sqInt fd, void *clientData, int flag);
static void disabler(sqInt fd, void *clientData, int flag) { count(fd, clientData, flag); aioDisable(fd); }
static void suspender(sqInt fd, void *clientData, int flag) { count(fd, clientData, flag); aioSuspend(fd, AIO_W); }

static void
polls(int n)
{
	while (n-- > 0) aioPoll(0);
}

/* poll for at most two seconds, until *counter is not 0 */
static int
pollUntil(int *counter)
{
	int i;

	for (i = 0; i < 200 && !*counter; i++) aioPoll(10 * 1000);
	return *counter;
}

static char buffer[65536];

static int
nonBlocking(int fd)
{
	return fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) == 0;
}

/* until it stays full: a connection moves on for a while, and macOS makes its buffers larger */
static int
fillUp(int fd)
{
	ssize_t written;
	long total;

	do {
		for (total = 0; (written = write(fd, buffer, sizeof(buffer))) > 0; total += written) ;
		if (errno != EAGAIN) return 0;
		usleep(20 * 1000);
	} while (total > 0);
	return 1;
}

/* uses the room it is told of, as a real one does */
static void
fillingWriter(sqInt fd, void *clientData, int flag)
{
	while (write(fd, buffer, sizeof(buffer)) > 0) ;
	rearmingWriter(fd, clientData, flag);
}

/* How often a writer may be called although nobody reads: macOS makes the buffers of a
   connection larger as time goes by, so there is room again */
#if defined(__linux__)
# define GROWTH 0
#else
# define GROWTH 20
#endif

static int
drain(int fd)
{
	while (read(fd, buffer, sizeof(buffer)) > 0) ;
	return errno == EAGAIN;
}

/* a connected pair of TCP sockets on the loopback interface, both non-blocking */
static int
tcpPair(int pair[2])
{
	struct sockaddr_in address;
	socklen_t size = sizeof(address);
	int listener = socket(AF_INET, SOCK_STREAM, 0);

	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (listener < 0
	 || bind(listener, (struct sockaddr *)&address, size)
	 || listen(listener, 1)
	 || getsockname(listener, (struct sockaddr *)&address, &size)
	 || (pair[0] = socket(AF_INET, SOCK_STREAM, 0)) < 0
	 || connect(pair[0], (struct sockaddr *)&address, size)
	 || (pair[1] = accept(listener, NULL, NULL)) < 0)
		return 0;
	close(listener);
	return nonBlocking(pair[0]) && nonBlocking(pair[1]);
}

/* The cases.  Each answers whether it passed. */

/* a pipe whose writer closed: on Linux EPOLLHUP alone */
static int
hangupPipe(void)
{
	Calls calls = { 0 };
	int p[2];

	must(pipe(p) == 0);
	aioEnable(p[0], &calls, AIO_EXT);
	aioHandle(p[0], count, AIO_R);
	polls(3);
	check(calls.reads == 0);
	close(p[1]);
	check(pollUntil(&calls.reads));
	polls(3);
	check(calls.reads == 1 && calls.writes == 0);
	check(read(p[0], buffer, 1) == 0);
	return 1;
}

/* a terminal whose program ended without a word */
static int
hangupPty(void)
{
	Calls calls = { 0 };
	int master = posix_openpt(O_RDWR | O_NOCTTY);
	int slave;
	pid_t pid;

	must(master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0);
	must((slave = open(ptsname(master), O_RDWR | O_NOCTTY)) >= 0);
	must((pid = fork()) >= 0);
	if (pid == 0) {
		usleep(50 * 1000);
		_exit(0);
	}
	close(slave);
	aioEnable(master, &calls, AIO_EXT);
	aioHandle(master, count, AIO_R);
	check(pollUntil(&calls.reads));
	check(calls.writes == 0);
	waitpid(pid, NULL, 0);
	return 1;
}

#if defined(__linux__)
/* an ICMP error for a datagram sent earlier: EPOLLERR alone */
static int
udpError(void)
{
	Calls calls = { 0 };
	struct sockaddr_in address;
	socklen_t size = sizeof(address);
	int closed = socket(AF_INET, SOCK_DGRAM, 0);
	int s = socket(AF_INET, SOCK_DGRAM, 0);

	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	must(closed >= 0 && s >= 0 && bind(closed, (struct sockaddr *)&address, size) == 0);
	must(getsockname(closed, (struct sockaddr *)&address, &size) == 0);
	close(closed);	/* nobody has this port now */
	must(connect(s, (struct sockaddr *)&address, size) == 0);
	aioEnable(s, &calls, 0);
	aioHandle(s, count, AIO_RX);
	must(send(s, "x", 1, 0) == 1);
	check(pollUntil(&calls.reads));
	check(calls.reads == 1 && calls.errors == 1 && calls.writes == 0);
	check(recv(s, buffer, 1, 0) == -1 && errno == ECONNREFUSED);
	/* the socket goes on: reading took the error */
	aioHandle(s, count, AIO_RX);
	polls(3);
	check(calls.reads == 1);
	return 1;
}
#endif

/* a peer that only shut down its sending side does not wake a writer that has no room:
   one that arms itself again would never let the VM sleep */
static int
halfClosedPeer(void)
{
	Calls calls = { 0 };
	int s[2], i;

	must(tcpPair(s));
	must(fillUp(s[0]));
	must(shutdown(s[1], SHUT_WR) == 0);
	usleep(20 * 1000);
	aioEnable(s[0], &calls, AIO_EXT);
	aioHandle(s[0], fillingWriter, AIO_WX);
	polls(200);
	check(calls.writes <= GROWTH);
	/* it still waits, and is called when there is room */
	rearm = 0;
	calls.writes = 0;
	for (i = 0; i < 200 && !calls.writes; i++) {
		must(drain(s[1]));
		aioPoll(10 * 1000);
	}
	polls(3);
	check(calls.writes == 1 && calls.reads == 0);
	return 1;
}

/* a handler that arms itself again, with its event ready already, is called by the next poll
   and not inside itself */
static int
rearmedInHandler(void)
{
	Calls calls = { 0 };
	int s[2];

	must(tcpPair(s));
	aioEnable(s[0], &calls, AIO_EXT);
	aioHandle(s[0], rearmingWriter, AIO_W);
	check(calls.writes == 0);
	check(pollUntil(&calls.writes));
	check(calls.writes == 1);
	polls(4);
	check(calls.writes == 5 && calls.reads == 0);
	return 1;
}

/* a writer waits, then a reader arms the same descriptor: both are served */
static int
cumulative(void)
{
	int s[2];

	must(tcpPair(s));
	must(fillUp(s[0]));
	aioEnable(s[0], NULL, AIO_EXT);
	aioHandle(s[0], writer, AIO_WX);
	aioHandle(s[0], reader, AIO_RX);
	must(write(s[1], "x", 1) == 1);
	check(pollUntil(&readerCalls.reads));
	check(readerCalls.reads == 1 && readerCalls.writes == 0 && writerCalls.writes <= GROWTH);
	/* the write side is still armed */
	while (!writerCalls.writes && aioPolls < 1000) {
		must(drain(s[1]));
		aioPoll(10 * 1000);
	}
	polls(3);
	check(writerCalls.writes == 1 && writerCalls.reads == 0 && readerCalls.reads == 1);
	return 1;
}

/* one handler for both directions is called for each, and once */
static int
sameHandler(void)
{
	Calls calls = { 0 };
	int s[2];

	must(tcpPair(s));
	must(write(s[1], "x", 1) == 1);
	usleep(20 * 1000);
	aioEnable(s[0], &calls, AIO_EXT);
	aioHandle(s[0], count, AIO_W);
	aioHandle(s[0], count, AIO_R);
	polls(5);
	check(calls.reads == 1 && calls.writes == 1);
	aioHandle(s[0], count, AIO_RW);
	polls(5);
	check(calls.reads == 2 && calls.writes == 2);
	return 1;
}

/* a descriptor enabled anew starts with nothing armed: it may be another file by now */
static int
enabledAnew(void)
{
	Calls old = { 0 }, new = { 0 };
	int s[2];

	must(tcpPair(s));
	aioEnable(s[0], &old, AIO_EXT);
	must(fillUp(s[0]));
	aioHandle(s[0], count, AIO_W);
	aioEnable(s[0], &new, AIO_EXT);
	aioHandle(s[0], count, AIO_R);
	must(drain(s[1]));
	usleep(20 * 1000);
	must(drain(s[1]));
	must(write(s[1], "x", 1) == 1);
	check(pollUntil(&new.reads));
	polls(3);
	check(new.reads == 1 && new.writes == 0 && old.reads == 0 && old.writes == 0);
	return 1;
}

/* only what is armed is delivered, also at a hangup, which makes both sides ready */
static int
unarmedDirection(void)
{
	Calls calls = { 0 };
	int s[2], master, slave;

	must(tcpPair(s));
	aioEnable(s[0], &calls, AIO_EXT);
	aioHandle(s[0], count, AIO_R);
	polls(3);
	check(calls.reads == 0 && calls.writes == 0);	/* it could write */
	aioSuspend(s[0], AIO_R);
	close(s[1]);
	usleep(20 * 1000);
	polls(3);
	check(calls.reads == 0 && calls.writes == 0);
	aioHandle(s[0], count, AIO_W);
	polls(3);
	check(calls.reads == 0 && calls.writes == 1);
	aioHandle(s[0], count, AIO_R);
	polls(3);
	check(calls.reads == 1 && calls.writes == 1);

	/* a terminal that hangs up, on Linux with EPOLLHUP alone, does not call the writer
	   of an earlier delivery, which aio still knows */
	memset(&calls, 0, sizeof(calls));
	must((master = posix_openpt(O_RDWR | O_NOCTTY)) >= 0 && grantpt(master) == 0 && unlockpt(master) == 0);
	must((slave = open(ptsname(master), O_RDWR | O_NOCTTY)) >= 0);
	aioEnable(master, &calls, AIO_EXT);
	aioHandle(master, count, AIO_W);
	check(pollUntil(&calls.writes));
	aioHandle(master, count, AIO_R);
	polls(3);
	check(calls.reads == 0 && calls.writes == 1);
	close(slave);
	check(pollUntil(&calls.reads));
	polls(3);
	check(calls.reads == 1 && calls.writes == 1);
	return 1;
}

/* a handler is called once, until aioHandle arms it again */
static int
oneShot(void)
{
	Calls calls = { 0 };
	int p[2];

	must(pipe(p) == 0 && write(p[1], "x", 1) == 1);
	aioEnable(p[0], &calls, AIO_EXT);
	aioHandle(p[0], count, AIO_R);
	polls(5);
	check(calls.reads == 1);
	aioHandle(p[0], count, AIO_R);
	polls(5);
	check(calls.reads == 2);
	return 1;
}

/* a handler may disable its descriptor, or suspend the other direction, both being ready */
static int
disableInHandler(void)
{
	Calls calls = { 0 };
	int s[2];

	must(tcpPair(s));
	must(write(s[1], "x", 1) == 1);
	usleep(20 * 1000);
	aioEnable(s[0], &calls, AIO_EXT);
	aioHandle(s[0], suspender, AIO_RW);
	polls(5);
	check(calls.reads + calls.writes >= 1);
#if defined(__linux__)	/* the read side comes first; kqueue gives them in any order */
	check(calls.reads == 1 && calls.writes == 0);
#endif
	memset(&calls, 0, sizeof(calls));
	aioHandle(s[0], disabler, AIO_RWX);
	polls(5);
	check(calls.reads + calls.writes == 1);
	aioHandle(s[0], count, AIO_RW);	/* unknown now: ignored */
	polls(5);
	check(calls.reads + calls.writes == 1);
	return 1;
}

#define Idle 1000
#define Turns 10	/* with many descriptors aioPollReady looks in some calls only */

static void
pollsReady(int n)
{
	while (n-- > 0) aioPollReady();
}

/* aioPollReady delivers what is ready, and costs no aioPoll when nothing is */
static int
pollReady(void)
{
	Calls idle = { 0 }, calls = { 0 };
	struct rlimit limit;
	char name[] = "/tmp/aioTest.XXXXXX";
	int p[2], q[2], i, fd, before;

	check(AIO_HAS_POLL_READY);
	must(getrlimit(RLIMIT_NOFILE, &limit) == 0);
	if (limit.rlim_cur < Idle + 100) {
		limit.rlim_cur = Idle + 100;
		must(setrlimit(RLIMIT_NOFILE, &limit) == 0);
	}
	aioPollReady();		/* no descriptor */
	check(aioPolls == 0);

	must(pipe(p) == 0 && pipe(q) == 0);
	aioEnable(p[0], &calls, AIO_EXT);
	aioPollReady();		/* one, not armed */
	check(calls.reads == 0);
	aioHandle(p[0], count, AIO_R);
	before = aioPolls;
	aioPollReady();		/* armed, not ready */
	check(calls.reads == 0);
	must(write(p[1], "x", 1) == 1);
	aioPollReady();
	check(calls.reads == 1 && aioPolls >= before + 1);
	aioPollReady();		/* one-shot */
	check(calls.reads == 1);

	for (i = 0; i < Idle; i++) {
		must((fd = dup(q[0])) >= 0);
		aioEnable(fd, &idle, AIO_EXT);
		aioHandle(fd, count, AIO_R);
	}
	before = aioPolls;
	pollsReady(100);
	check(idle.reads == 0);
#if defined(__linux__)	/* a kqueue is cheap to ask: there aioPollReady is one aioPoll */
	check(aioPolls == before);
#endif
	aioHandle(p[0], count, AIO_R);	/* it still has its byte */
	pollsReady(Turns);
	check(calls.reads == 2 && calls.lastFd == p[0] && idle.reads == 0);

#if defined(__linux__)	/* a kqueue forgets a descriptor that is closed */
	/* closed underneath aio: reported as an error, once */
	must((fd = dup(q[0])) >= 0);
	aioEnable(fd, &calls, AIO_EXT);
	aioHandle(fd, count, AIO_R);
	close(fd);
	pollsReady(Turns);
	check(calls.reads == 3 && calls.errors == 1 && calls.lastFd == fd);
	aioDisable(fd);
#endif

	/* a regular file, which epoll refuses, is always ready */
	memset(&calls, 0, sizeof(calls));
	must((fd = mkstemp(name)) >= 0);
	unlink(name);
	must(write(fd, "x", 1) == 1 && lseek(fd, 0, SEEK_SET) == 0);
	aioEnable(fd, &calls, AIO_EXT);
	aioHandle(fd, count, AIO_R);
	pollsReady(Turns);
	check(calls.reads == 1 && calls.lastFd == fd && idle.reads == 0);
	return 1;
}

/* aioFini forgets what aio took over, keeps the external descriptors, and aio goes on */
static int
fini(void)
{
	Calls external = { 0 }, own = { 0 }, later = { 0 };
	int p[2], s[2], t[2];

	must(pipe(p) == 0 && tcpPair(s));
	aioEnable(s[0], &own, 0);
	aioHandle(s[0], count, AIO_RX);
	aioEnable(p[0], &external, AIO_EXT);
	aioHandle(p[0], count, AIO_R);
	aioFini();
#if defined(__linux__)	/* the other one is empty */
	must(write(s[1], "x", 1) == 1);	/* raises SIGIO: nobody disabled that */
	usleep(20 * 1000);
	polls(3);
	check(own.reads == 0);
#endif
	must(write(p[1], "x", 1) == 1);
	check(pollUntil(&external.reads));

	/* a socket opened afterwards, as by a SocketPlugin loaded again */
	must(tcpPair(t));
	aioEnable(t[0], &later, 0);
	aioHandle(t[0], count, AIO_RX);
	must(write(t[1], "x", 1) == 1);
	check(pollUntil(&later.reads));
	check(later.reads == 1 && external.reads == 1);
	return 1;
}

static struct { const char *name; int (*run)(void); } cases[] = {
	{ "hangup-pipe", hangupPipe },
	{ "hangup-pty", hangupPty },
#if defined(__linux__)
	{ "udp-error", udpError },
#endif
	{ "half-closed-peer", halfClosedPeer },
	{ "rearmed-in-handler", rearmedInHandler },
	{ "cumulative", cumulative },
	{ "same-handler", sameHandler },
	{ "enabled-anew", enabledAnew },
	{ "unarmed-direction", unarmedDirection },
	{ "one-shot", oneShot },
	{ "disable-in-handler", disableInHandler },
	{ "poll-ready", pollReady },
	{ "fini", fini },
};

int
main(int argc, char **argv)
{
	int failed = 0;
	size_t i;

	setvbuf(stdout, NULL, _IONBF, 0);
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		int wanted = argc < 2, status, j;
		pid_t pid;

		for (j = 1; j < argc; j++) wanted |= !strcmp(argv[j], cases[i].name);
		if (!wanted) continue;
		printf("aio %s: ", cases[i].name);
		if ((pid = fork()) == 0) {
			alarm(20);
			aioInit();
			_exit(cases[i].run() ? 0 : 1);
		}
		if (pid < 0 || waitpid(pid, &status, 0) != pid) {
			perror("fork");
			return 1;
		}
		if (WIFSIGNALED(status)) printf("signal %d (%s): ", WTERMSIG(status), strsignal(WTERMSIG(status)));
		failed += status != 0;
		printf("%s\n", status == 0 ? "ok" : "FAILED");
	}
	return failed != 0;
}
