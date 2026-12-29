/* pollhost.c -- see pollhost.h */

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <time.h>

#include "pollhost.h"

#define MAX_DESCRIPTORS 2048

typedef struct {
	int fd, armed;
	void *data;
	PollHandler handler;
} Watch;

static Watch watches[MAX_DESCRIPTORS];
static int count, mistakes;
static int signals[POLLHOST_SEMAPHORES];

static void
mistake(const char *what, int fd)
{
	mistakes++;
	printf("pollhost: %s %d\n", what, fd);
}

static Watch *
find(int fd)
{
	int i;

	for (i = 0; i < count; i++) {
		if (watches[i].fd == fd) {
			return &watches[i];
		}
	}
	return NULL;
}

void
pollhost_enable(int fd, void *data)
{
	if (find(fd) != NULL) {
		mistake("enabled twice:", fd);
		return;
	}
	if (count == MAX_DESCRIPTORS || fcntl(fd, F_GETFD) == -1) {
		mistake("cannot enable", fd);
		return;
	}
	watches[count++] = (Watch){ .fd = fd, .data = data };
}

void
pollhost_arm(int fd, PollHandler handler, int directions)
{
	Watch *w = find(fd);

	if (w == NULL) {
		mistake("armed and not enabled:", fd);
		return;
	}
	w->handler = handler;
	w->armed |= directions;
}

void
pollhost_disable(int fd)
{
	Watch *w = find(fd);

	if (w == NULL) {
		mistake("disabled and not enabled:", fd);
		return;
	}
	if (fcntl(fd, F_GETFD) == -1) {
		mistake("closed before it is disabled:", fd);
	}
	*w = watches[--count];
}

void
pollhost_forget(void)
{
	count = 0;
}

int
pollhost_run(int ms)
{
	static struct pollfd fds[MAX_DESCRIPTORS];
	int n = 0, called = 0, i;

	for (i = 0; i < count; i++) {
		if (watches[i].armed != 0) {
			fds[n].fd = watches[i].fd;
			fds[n].revents = 0;
			fds[n++].events = (short)(((watches[i].armed & POLLHOST_READ) != 0 ? POLLIN : 0)
				| ((watches[i].armed & POLLHOST_WRITE) != 0 ? POLLOUT : 0));
		}
	}
	if (poll(fds, (nfds_t)n, ms) <= 0) {
		return 0;
	}
	for (i = 0; i < n; i++) {
		Watch *w = find(fds[i].fd);		/* (a handler may have disabled it) */
		int direction;

		if (fds[i].revents == 0) {
			continue;
		}
		if ((fds[i].revents & POLLNVAL) != 0) {
			mistake("closed and still armed:", fds[i].fd);
			if (w != NULL) {
				w->armed = 0;	/* (once is enough) */
			}
			continue;
		}
		if ((fds[i].revents & (POLLIN | POLLOUT)) == 0) {
			fds[i].revents |= POLLIN | POLLOUT;	/* a hangup or an error alone */
		}
		for (direction = POLLHOST_READ; direction <= POLLHOST_WRITE; direction <<= 1, w = find(fds[i].fd)) {
			if (w != NULL && (w->armed & direction) != 0
			    && (fds[i].revents & (direction == POLLHOST_READ ? POLLIN : POLLOUT)) != 0) {
				w->armed &= ~direction;
				w->handler(w->fd, w->data);
				called++;
			}
		}
	}
	return called;
}

void
pollhost_pretend(void)
{
	int fds[MAX_DESCRIPTORS], n = count, i;

	for (i = 0; i < n; i++) {
		fds[i] = watches[i].fd;
	}
	for (i = 0; i < n; i++) {
		Watch *w = find(fds[i]);

		if (w != NULL && w->armed != 0) {
			w->armed = 0;
			w->handler(w->fd, w->data);
		}
	}
}

int
pollhost_enabled(void)
{
	return count;
}

int
pollhost_mistakes(void)
{
	return mistakes;
}

void
pollhost_signal(long semaphore)
{
	if (semaphore <= 0 || semaphore >= POLLHOST_SEMAPHORES) {
		mistake("a signal of the semaphore", (int)semaphore);
		return;
	}
	signals[semaphore]++;
}

int
pollhost_signals(long semaphore)
{
	const int n = signals[semaphore];

	signals[semaphore] = 0;
	return n;
}

static long
nowMs(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int
pollhost_wait(long semaphore, int ms)
{
	const long end = nowMs() + ms;

	while (signals[semaphore] == 0) {
		const long left = end - nowMs();

		if (left <= 0) {
			return 0;
		}
		pollhost_run((int)left);
	}
	signals[semaphore] = 0;
	return 1;
}
