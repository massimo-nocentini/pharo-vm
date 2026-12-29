/* gvPty.c -- the pseudo-terminals of the GhosttyPlugin's engine: the traffic
 * between a program and a terminal, and the end of the program.
 *
 * There is no thread.  The master side does not block, and the VM's aio says
 * when it is ready; a second descriptor for each child, which aio watches too,
 * becomes readable when the child ends (gvExitDescriptor).  Both only signal
 * the semaphore of the image, which then pumps: gvPtyPump moves the bytes, for
 * a bounded time.
 *
 * A child is reaped by its own pid only, by reap(), and nothing here handles
 * SIGCHLD: so other plugins can wait for their children.
 */

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "gvEngine.h"

/* What is read ahead of the terminal.  Ctrl-C makes the kernel forget what it
 * still holds of the output (but for 4 KB, on Linux), not what was read: 64 KB
 * of sequences that take 14 ms each would go on for a minute.  So it is little,
 * and less while the terminal is slow (see gather).  A read of a Linux
 * pseudo-terminal gives no more than this at a time anyway. */
#define OUTPUT_SIZE 4096
#define SMALLEST_GATHER 64
#define WRITE_SIZE (1 << 16)
#define CHUNK_SIZE 4096

/* A program that was started.  It lives longer than its gvPty when that is
 * released first, and is allocated before the start: so a release cannot fail. */
typedef struct Child {
	struct Child *next;
	int pid;
	int exitDescriptor;	/* -1: none (any more) */
	int status;		/* as gvPtyStatus answers it; GV_RUNNING: not reaped */
	int released;		/* no gvPty has it: it is freed once it is reaped */
	int64_t semaphore;	/* 0: signal nobody */
} Child;

/* A piece of the input that waits.  The last one takes more while it has room,
 * so many keys do not make many of them, and nothing is ever moved.  There is
 * always one: when all is written a small one is kept. */
typedef struct Chunk {
	struct Chunk *next;
	size_t at, size, capacity;
	uint8_t bytes[];
} Chunk;

struct gvPty {
	int master;			/* -1: closed */
	Child *child;
	Chunk *first, *last;
	size_t queued;			/* bytes in them */
	size_t queuedReplies;		/* of replies, since queued was last 0 */
	uint8_t lastInput;		/* the last byte that the user sent */
	uint8_t *output;		/* what was read and is not fed: at .. size */
	size_t outputAt, outputSize;
	size_t gather;			/* how much to read next: halved by each pump that
					 * leaves some of it, doubled when all is fed */
};

static Child *children;


/*** Children ***/

static void
signalImage(const Child *c)
{
	if (c->semaphore != 0) {
		gvTheHost()->signal(c->semaphore);
	}
}

static void
closeExitDescriptor(Child *c)
{
	const int fd = c->exitDescriptor;

	c->exitDescriptor = -1;
	if (fd != -1) {
		gvTheHost()->disable(fd);
		close(fd);
	}
}

/* Whether the child has ended.  The only place that waits for it, and never
 * twice: after a waitpid that succeeded the pid may be somebody else's, while
 * the exit descriptor is still readable. */
static int
reap(Child *c)
{
	pid_t answer;
	int status;

	if (c->status != GV_RUNNING) {
		return 1;
	}
	/* (a program that asked to be traced by its parent, which is us, also
	 * answers when a signal stops it: that is no end) */
	do {
		answer = waitpid((pid_t)c->pid, &status, WNOHANG);
	} while (answer == -1 ? errno == EINTR : answer != 0 && !WIFEXITED(status) && !WIFSIGNALED(status));
	if (answer == 0) {
		return 0;
	}
	/* (an error is ECHILD: SIGCHLD is ignored, or somebody has waited for every child) */
	c->status = answer == -1 ? -1 : WIFSIGNALED(status) ? 256 + WTERMSIG(status) : WEXITSTATUS(status);
	closeExitDescriptor(c);
	return 1;
}

/* The same for a question of the image.  Then no descriptor will tell that the
 * child has ended, and another process of the image may wait for that. */
static int
hasEnded(Child *c)
{
	if (c->status == GV_RUNNING && reap(c)) {
		signalImage(c);
	}
	return c->status != GV_RUNNING;
}

static void
freeChild(Child *c)
{
	Child **p = &children;

	while (*p != c) {
		p = &(*p)->next;
	}
	*p = c->next;
	closeExitDescriptor(c);
	free(c);
}

/* Reaps the released children that no descriptor tells of */
static void
sweep(void)
{
	Child *c, *next;

	for (c = children; c != NULL; c = next) {
		next = c->next;		/* (without a descriptor aio is not called, so nobody else changes the list) */
		if (c->released && c->exitDescriptor == -1 && reap(c)) {
			freeChild(c);
		}
	}
}

GV_API uint32_t
gvChildren(void)
{
	const Child *c;
	uint32_t n = 0;

	sweep();
	for (c = children; c != NULL; c = c->next) {
		n += c->status == GV_RUNNING;
	}
	return n;
}

GV_API void
gvPtyMuteAll(void)
{
	Child *c;

	for (c = children; c != NULL; c = c->next) {
		c->semaphore = 0;
	}
}

GV_API void
gvPtyForgetReleased(void)
{
	Child *c;

	for (;;) {	/* (from the start again: on macOS freeChild may free others) */
		for (c = children; c != NULL && !c->released; c = c->next) {
		}
		if (c == NULL) {
			return;
		}
		freeChild(c);
	}
}

GV_API void
gvReady(int fd, void *data)
{
	Child *c = data;

	if (fd == c->exitDescriptor) {
		if (!reap(c)) {
			/* A debugger has the child and will give it back: until then the
			 * descriptor stays readable, so go on without it. */
			closeExitDescriptor(c);
		} else if (c->released) {
			freeChild(c);
			return;
		}
	}
	signalImage(c);
}


/*** The input that waits ***/

static Chunk *
newChunk(size_t capacity)
{
	Chunk *chunk = malloc(sizeof *chunk + capacity);

	if (chunk != NULL) {
		chunk->next = NULL;
		chunk->at = chunk->size = 0;
		chunk->capacity = capacity;
	}
	return chunk;
}

/* Puts all of the bytes at the end, or none: answers whether there was memory */
static int
enqueue(gvPty *p, const uint8_t *data, size_t size)
{
	Chunk *last = p->last, *more;
	size_t n = last->capacity - last->size;

	n = size < n ? size : n;
	if (n < size) {
		more = newChunk(size - n > CHUNK_SIZE ? size - n : CHUNK_SIZE);
		if (more == NULL) {
			return 0;
		}
		more->size = size - n;
		memcpy(more->bytes, data + n, size - n);
		last->next = more;
		p->last = more;
	}
	memcpy(last->bytes + last->size, data, n);
	last->size += n;
	p->queued += size;
	return 1;
}

/* n bytes of the first chunk are written */
static void
dequeue(gvPty *p, size_t n)
{
	Chunk *first = p->first, *next = first->next;

	first->at += n;
	p->queued -= n;
	if (first->at == first->size) {
		if (next == NULL && (first->capacity == CHUNK_SIZE || (next = newChunk(CHUNK_SIZE)) == NULL)) {
			first->at = first->size = 0;
		} else {
			p->first = next;
			if (next->next == NULL) {
				p->last = next;
			}
			free(first);
		}
	}
	if (p->queued == 0) {
		p->queuedReplies = 0;
	}
}

/* Drops the first bytes, all but the last left of them */
static void
dropQueue(gvPty *p, size_t left)
{
	while (p->queued > left) {
		const size_t n = p->first->size - p->first->at, most = p->queued - left;

		dequeue(p, n < most ? n : most);
	}
}

/* Writes what waits: until all is gone, the kernel takes no more, most bytes
 * are written or deadline has come.  Answers whether the kernel takes more.
 * While nobody has the slave open Linux takes some 11 KB and then answers
 * EAGAIN; an EIO means the same: the program may open it again. */
static int
flush(gvPty *p, size_t most, int64_t deadline)
{
	while (p->queued != 0 && most != 0) {
		const Chunk *first = p->first;
		size_t n = first->size - first->at;
		ssize_t written;

		n = n < WRITE_SIZE ? n : WRITE_SIZE;
		written = write(p->master, first->bytes + first->at, n < most ? n : most);
		if (written > 0) {
			dequeue(p, (size_t)written);
			most -= (size_t)written;
			if (gvNow() >= deadline) {
				break;
			}
		} else if (written == 0 || errno != EINTR) {
			return 0;
		}
	}
	return 1;
}


/*** Life ***/

/* The process forked itself (OSProcess does): the copy must not read what the
 * programs write, nor signal or reap the children of its parent; and while it
 * held a copy of a master, closing the parent's would not hang up the program.
 * So every handle is stale here. */
static pthread_t vmThread;
static int handlesFork;
static int spawning;	/* on macOS gvSpawn forks, and that copy becomes the program */

#ifdef __APPLE__
static void
noDisable(int fd)
{
	(void)fd;
}
#endif

static void
afterFork(void)
{
#ifdef __APPLE__
	gvHost host, quiet;
#endif
	Child *c;

	/* another thread's fork ends in an exec, and may have interrupted the engine */
	if (spawning || !pthread_equal(pthread_self(), vmThread)) {
		return;
	}
#ifdef __APPLE__
	/* (a kqueue is not inherited: there is nothing to disable) */
	host = quiet = *gvTheHost();
	quiet.disable = noDisable;
	gvEngineInit(&quiet);
#endif
	for (c = children; c != NULL; c = c->next) {
		c->status = -1;
		closeExitDescriptor(c);
	}
	gvReleaseAll();
	gvPtyForgetReleased();
#ifdef __APPLE__
	gvEngineInit(&host);
#endif
}

GV_API int
gvEngineShutdown(void)
{
#ifndef __GLIBC__
	/* glibc drops the handler when the module is unloaded; others keep calling it */
	if (handlesFork) {
		return 0;
	}
#endif
	gvReleaseAll();
	gvPtyForgetReleased();
	return 1;
}

static void
arm(const gvPty *p, int directions)
{
	gvTheHost()->arm(p->master, directions);
}

GV_API int64_t
gvPtySpawn(const gvProgram *program, int64_t semaphore)
{
	gvPty *p;
	Child *c;
	int64_t handle;
	int code;

	sweep();
	if (gvLive(GV_KIND_PTY) >= GV_MAX_PTYS) {
		return GV_E_LIMIT;
	}
	if ((code = gvHandleReserve()) != 0) {
		return code;
	}
	if (!handlesFork) {
		if (pthread_atfork(NULL, NULL, afterFork) != 0) {
			return GV_E_NOMEM;
		}
		handlesFork = 1;
	}
	vmThread = pthread_self();
	/* all the memory first: nothing may fail once the program runs */
	p = calloc(1, sizeof *p);
	c = calloc(1, sizeof *c);
	if (p == NULL || c == NULL || (p->output = malloc(OUTPUT_SIZE)) == NULL
	    || (p->first = p->last = newChunk(CHUNK_SIZE)) == NULL) {
		code = GV_E_NOMEM;
	} else {
		spawning = 1;
		code = gvSpawn(program, &p->master, &c->pid);
		spawning = 0;
	}
	if (code != 0) {
		if (p != NULL) {
			free(p->first);
			free(p->output);
		}
		free(c);
		free(p);
		return code;
	}
	p->gather = SMALLEST_GATHER;
	c->exitDescriptor = gvExitDescriptor(c->pid);
	c->status = GV_RUNNING;
	c->semaphore = semaphore;
	c->next = children;
	children = c;
	p->child = c;
	handle = gvHandleNew(GV_KIND_PTY, p);
	gvTheHost()->enable(p->master, c);
	if (c->exitDescriptor != -1) {
		gvTheHost()->enable(c->exitDescriptor, c);
		gvTheHost()->arm(c->exitDescriptor, GV_READ);
	}
	arm(p, GV_READ);
	return handle;
}

GV_API void
gvPtyClose(gvPty *p)
{
	const int master = p->master;
	Chunk *chunk;

	if (master == -1) {
		return;
	}
	p->master = -1;
	gvTheHost()->disable(master);
	close(master);
	while ((chunk = p->first) != NULL) {
		p->first = chunk->next;
		free(chunk);
	}
	free(p->output);
	p->output = NULL;
	p->queued = p->outputAt = p->outputSize = 0;
}

GV_API void
gvPtyFree(gvPty *p)
{
	Child *c = p->child;

	c->semaphore = 0;	/* the image gives the index to somebody else */
	gvPtyClose(p);
	free(p);
	if (reap(c)) {
		freeChild(c);
	} else {
		c->released = 1;
	}
	sweep();
}


/*** Traffic ***/

/* Queues the replies of the terminal.  A program that asks and never reads
 * must not fill the memory, nor the queue, where the user's keys go: so the
 * replies have a limit of their own, and those over it are dropped. */
static void
enqueueReplies(gvPty *p, gvTerm *t)
{
	const uint8_t *replies;
	const size_t n = gvTermReplies(t, &replies);
	int dropped;

	if (n == 0) {
		return;
	}
	dropped = p->queuedReplies + n > GV_MAX_REPLY || !enqueue(p, replies, n);
	if (!dropped) {
		p->queuedReplies += n;
	}
	gvTermForgetReplies(t, dropped);
}

/* Reads into the empty buffer until it is full, there is no more, or deadline
 * has come.  A program that writes line by line gives 50 bytes to a read, and
 * the terminal is faster with more at a time.  Answers whether there may be
 * more now, and otherwise in *hungUp whether nobody has the slave open. */
static int
fill(gvPty *p, int64_t deadline, int *hungUp)
{
	p->outputAt = p->outputSize = 0;
	for (;;) {
		const ssize_t n = read(p->master, p->output + p->outputSize, p->gather - p->outputSize);

		if (n > 0) {
			p->outputSize += (size_t)n;
			if (p->outputSize == p->gather || gvNow() >= deadline) {
				return 1;
			}
		} else if (n == 0 || errno != EINTR) {
			*hungUp = n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK);
			return 0;
		}
	}
}

GV_API int64_t
gvPtyPump(gvPty *p, gvTerm *t, int64_t budget)
{
	const int64_t deadline = gvNow() + budget;
	const uint8_t *replies;
	int64_t fed = 0;
	int ended, takes, hungUp = 0;

	if (p->master == -1) {
		return GV_E_CLOSED;
	}
	/* before reading: what a program wrote before its end can be read then */
	ended = reap(p->child);
	enqueueReplies(p, t);	/* (that of a resize) */
	takes = flush(p, SIZE_MAX, deadline);
	for (;;) {
		size_t n;

		if (p->outputAt == p->outputSize && !fill(p, deadline, &hungUp) && p->outputSize == 0) {
			if (ended || !reap(p->child)) {
				break;
			}
			ended = 1;	/* since then: read once more */
			continue;
		}
		n = gvFeed(t, p->output + p->outputAt, p->outputSize - p->outputAt, 0);
		p->outputAt += n;
		fed += (int64_t)n;
		if (gvTermReplies(t, &replies) != 0) {
			enqueueReplies(p, t);
			takes = takes && flush(p, SIZE_MAX, deadline);
		}
		if (p->outputAt == p->outputSize) {
			p->gather = p->gather * 2 < OUTPUT_SIZE ? p->gather * 2 : OUTPUT_SIZE;
		}
		if (gvNow() >= deadline) {
			if (p->outputAt != p->outputSize && p->gather > SMALLEST_GATHER) {
				p->gather /= 2;
			}
			return fed << 2 | GV_PUMP_MORE;
		}
	}
	if (ended) {
		dropQueue(p, 0);
		return fed << 2 | GV_PUMP_END;
	}
	/* A terminal that has hung up is always ready, so arming it would tell
	 * nothing; the program may open it again (/dev/tty). */
	if (hungUp) {
		return fed << 2 | GV_PUMP_RETRY;
	}
	arm(p, p->queued != 0 ? GV_READ | GV_WRITE : GV_READ);
	return fed << 2 | (p->child->exitDescriptor == -1 ? GV_PUMP_RETRY : GV_PUMP_WAIT);
}

/* Where the first character is that the kernel turns into a signal and that
 * makes it forget the input before it: Ctrl-C, Ctrl-\ and Ctrl-Z, unless the
 * program has set the terminal otherwise (its modes are those that the master
 * answers).  Answers whether there is one. */
static int
findInterrupt(const gvPty *p, const uint8_t *data, size_t size, size_t *place)
{
	static const int names[] = { VINTR, VQUIT, VSUSP };
	struct termios modes;
	size_t at = size, i;

	if (tcgetattr(p->master, &modes) != 0 || (modes.c_lflag & ISIG) == 0 || (modes.c_lflag & NOFLSH) != 0) {
		return 0;
	}
	for (i = 0; i < sizeof names / sizeof names[0]; i++) {
		const cc_t c = modes.c_cc[names[i]];
		const uint8_t *found = c == _POSIX_VDISABLE ? NULL : memchr(data, c, at);

		if (found != NULL) {
			at = (size_t)(found - data);
		}
	}
	/* (after Ctrl-V it is a character like others) */
	if (at == size || ((modes.c_lflag & ICANON) != 0 && (modes.c_lflag & IEXTEN) != 0
	    && (at != 0 ? data[at - 1] : p->lastInput) == modes.c_cc[VLNEXT])) {
		return 0;
	}
	*place = at;
	return 1;
}

GV_API int64_t
gvPtyWrite(gvPty *p, const uint8_t *data, size_t size)
{
	const size_t limit = GV_MAX_QUEUE - GV_MAX_REPLY;
	size_t before = 0;
	int interrupts;

	if (p->master == -1) {
		return GV_E_CLOSED;
	}
	interrupts = size != 0 && findInterrupt(p, data, size, &before);
	if (size > limit || (!interrupts && p->queued > limit - size)) {
		return GV_E_LIMIT;
	}
	size -= before;
	if (size != 0) {
		if (!enqueue(p, data + before, size)) {
			return GV_E_NOMEM;
		}
		p->lastInput = data[before + size - 1];
	}
	if (interrupts) {
		/* A program that does not read leaves the kernel's buffer full, and
		 * then a Ctrl-C is not even looked at.  So what the kernel does when
		 * it sees one is done before. */
		dropQueue(p, size);
		p->queuedReplies = 0;
		gvForgetTraffic(p->master);
	}
	flush(p, WRITE_SIZE, INT64_MAX);
	if (p->queued != 0 && hasEnded(p->child)) {
		dropQueue(p, 0);	/* nobody will read it, and nobody pumps any more */
	} else if (p->queued != 0) {
		arm(p, GV_WRITE);
	}
	return (int64_t)p->queued;
}

GV_API int
gvPtyResize(gvPty *p, int columns, int rows, int pixelWidth, int pixelHeight)
{
	return p->master == -1 ? GV_E_CLOSED : gvSetSize(p->master, columns, rows, pixelWidth, pixelHeight);
}

GV_API int
gvPtySignal(gvPty *p, int number)
{
	Child *c = p->child;

	return hasEnded(c) ? -ESRCH : gvSendSignal(c->pid, c->exitDescriptor, number);
}

GV_API int
gvPtyStatus(gvPty *p)
{
	sweep();
	hasEnded(p->child);
	return p->child->status;
}

GV_API int
gvPtyPid(const gvPty *p)
{
	return p->child->pid;
}
