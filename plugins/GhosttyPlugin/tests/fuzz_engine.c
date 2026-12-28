/* fuzz_engine.c -- libFuzzer over the engine's terminals (run-c-tests.sh,
 * lane fuzz): an input is a list of operations, each one byte and its
 * operands.  Buffers have their exact size, so AddressSanitizer sees what is
 * written past one; the library itself is not instrumented.  At the end it
 * prints the slowest slice that it met. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __linux__
# include <sys/syscall.h>
# include <unistd.h>
#endif

#include "gvEngine.h"

#ifdef __linux__
/* The library maps its pages at ever lower addresses.  ASan's munmap writes
 * the shadow of each and never gives it back, gigabytes a minute, which looks
 * like a leak: these calls go to the kernel (the linker's --wrap). */
void *__wrap_mmap64(void *at, size_t size, int protection, int flags, int file, int64_t offset);
int __wrap_munmap(void *at, size_t size);

void *
__wrap_mmap64(void *at, size_t size, int protection, int flags, int file, int64_t offset)
{
	return (void *)syscall(SYS_mmap, at, size, protection, flags, file, offset);
}

int
__wrap_munmap(void *at, size_t size)
{
	return (int)syscall(SYS_munmap, at, size);
}
#endif

typedef struct {
	const uint8_t *p, *end;
} Input;

static double slowest;
static uint8_t slowestBytes[256];
static size_t slowestSize;

static uint32_t
take(Input *in, int n)
{
	uint32_t v = 0;

	while (n-- > 0) {
		v = v << 8 | (in->p < in->end ? *in->p++ : 0);
	}
	return v;
}

static size_t
takeBytes(Input *in, size_t most, const uint8_t **bytes)
{
	size_t n = take(in, 1) * 4, left = (size_t)(in->end - in->p);

	n = n < left ? n : left;
	n = n < most ? n : most;
	*bytes = in->p;
	in->p += n;
	return n;
}

static double
cpuMs(void)
{
	struct timespec t;

	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void
require(int ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "fuzz_engine: %s\n", what);
		abort();
	}
}

static void
report(void)
{
	size_t i;

	fprintf(stderr, "fuzz: slowest slice %.2f ms of CPU:", slowest);
	for (i = 0; i < slowestSize; i++) {
		fprintf(stderr, slowestBytes[i] >= 32 && slowestBytes[i] < 127 ? "%c" : "\\x%02x", slowestBytes[i]);
	}
	fprintf(stderr, "\n");
}

static void
feed(gvTerm *t, const uint8_t *data, size_t size)
{
	size_t at = 0;
	int none = 0;

	while (at < size) {
		double before = cpuMs(), ms;
		size_t n = gvFeed(t, data + at, size - at, 0);

		ms = cpuMs() - before;
		require(n <= 256 && n <= size - at, "the size of a slice");
		none = n == 0 ? none + 1 : 0;
		/* (65535 letters in parts of 128: these terminals have at most 256 columns) */
		require(none <= 512, "a repeat without an end");
		if (ms > slowest) {
			slowest = ms;
			slowestSize = n;
			memcpy(slowestBytes, data + at, n);
		}
		at += n;
	}
}

static void
frame(gvTerm *t, Input *in)
{
	static uint32_t header[GV_HEADER_WORDS];
	uint32_t none[1] = { 0 };
	size_t clusterSize = take(in, 1), cells, rows, at = 0;
	uint8_t *clusters = malloc(clusterSize + 1);
	uint32_t *grid, *dirty;
	int n, i;

	require(gvTermFrame(t, header, none, 0, none, 0, clusters, clusterSize) == -3, "a frame without room");
	cells = (size_t)header[GV_H_COLUMNS] * header[GV_H_ROWS];
	rows = header[GV_H_ROWS];
	grid = malloc(cells * GV_CELL_WORDS * 4);
	dirty = malloc(rows * 4);
	n = gvTermFrame(t, header, grid, cells * GV_CELL_WORDS, dirty, rows, clusters, clusterSize);
	require(n == -1 || (n >= 0 && (size_t)n <= rows), "the answer of a frame");
	for (i = 0; i < n; i++) {
		require(dirty[i] < rows && (i == 0 || dirty[i] > dirty[i - 1]), "the dirty rows");
	}
	while (n >= 0 && at < header[GV_H_CLUSTER_BYTES]) {
		uint32_t record[2];

		require(at + 8 <= clusterSize, "a cluster's head");
		memcpy(record, clusters + at, 8);
		at += 8;
		require(record[0] < cells && record[1] <= clusterSize - at, "a cluster");
		at += (record[1] + 3) & ~(size_t)3;
	}
	free(grid);
	free(dirty);
	free(clusters);
}

int LLVMFuzzerInitialize(int *argc, char ***argv);
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int
LLVMFuzzerInitialize(int *argc, char ***argv)
{
	gvHost host = { .seed = 1 };

	(void)argc;
	(void)argv;
	gvEngineInit(&host);
	atexit(report);
	return 0;
}

int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	Input in = { data, data + size };
	int64_t h = gvTermNew(1 + take(&in, 1), 1 + take(&in, 1) % 100, 1 + take(&in, 1), 1 + take(&in, 1), take(&in, 1) * 1000);
	const uint8_t *bytes;
	uint8_t *out;
	void *found = NULL;
	gvTerm *t;
	size_t n, room;
	int64_t answer;

	if (h == GV_E_NOMEM) {
		return 0;
	}
	require(h > 0 && gvFind(h, GV_KIND_TERMINAL, &found) == 0, "a new terminal");
	t = found;
	while (in.p < in.end) {
		uint32_t op = take(&in, 1) % 12;

		room = take(&in, 1);
		out = malloc(room + 1);
		answer = 0;
		switch (op) {
		case 0: case 1: case 2: case 3:
			n = takeBytes(&in, 1020, &bytes);
			feed(t, bytes, n);
			break;
		case 4:
			gvTermResize(t, 1 + take(&in, 1), 1 + take(&in, 1) % 100, 1 + take(&in, 2), 1 + take(&in, 2));
			break;
		case 5:
			frame(t, &in);
			break;
		case 6: {
			uint32_t action = take(&in, 1) % 4, key = take(&in, 1), modifiers = take(&in, 2), consumed = take(&in, 2);
			uint32_t unshifted = take(&in, 3) % 0x110000;

			n = takeBytes(&in, 64, &bytes);
			answer = gvTermKey(t, (int)action, (int)key, modifiers, consumed, bytes, n, unshifted, out, room);
			break;
		}
		case 7: {
			uint32_t action = take(&in, 1) % 4, button = take(&in, 1) % 13, modifiers = take(&in, 2);
			double x = (int32_t)take(&in, 4) / 100.0, y = (int32_t)take(&in, 4) / 100.0;

			answer = gvTermMouse(t, (int)action, (int)button, modifiers, (int)(room & 1), x, y, out, room);
			break;
		}
		case 8:
			n = takeBytes(&in, 1020, &bytes);
			answer = gvTermPaste(t, bytes, n, out, room);
			break;
		case 9:
			answer = gvTermFocus(t, (int)(room & 1), out, room);
			break;
		case 10:
			answer = (int64_t)gvTermTakeReply(t, out, room);
			gvTermTitle(t, &bytes);
			gvTermIsHeld(t);
			break;
		default:
			if (room & 1) {
				gvTermScroll(t, (int32_t)take(&in, 4));
			} else {
				gvTermScrollToBottom(t);
				gvTermSetColors(t, take(&in, 3), take(&in, 3));
			}
		}
		require(answer <= (int64_t)room, "more bytes than there is room for");
		free(out);
	}
	require(gvRelease(h) == 0, "a release");
	return 0;
}
