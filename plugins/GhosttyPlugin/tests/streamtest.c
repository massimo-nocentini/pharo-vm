/* streamtest.c -- the engine against the library itself (run-c-tests.sh, lane
 * engine).  gvFeed feeds a long repeat (CSI n b) in parts, for which it
 * follows the library's parser; a new version of that may read a stream in
 * another way.  Random streams of pieces of sequences are fed
 * - to two terminals, one through gvFeed in small pieces and one directly:
 *   the frames must be the same, so nothing was taken for a repeat wrongly;
 * - to a terminal of one column after a wide character, where a whole repeat
 *   takes 300 ms: no slice may take over 25 in three runs (limit.h), so no
 *   repeat was missed.
 *
 *   streamtest <streams> [limit]	(without "limit" the times are only printed) */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <ghostty/vt.h>

#include "gvEngine.h"
#include "limit.h"

static const char *const pieces[] = {
	"\033", "\033[", "\033[", "\033[", "\x9b", "\x9b", "[", ";", ":", "?", "<", "$", " ", "(", "b", "b", "b", "b",
	"0", "1", "9", "300", "65535", "999999", "a", "e\xcc\x81", "\xe4\xb8\xad", "\x18", "\x1a", "\x7f", "\n", "\r", "\a",
	"\x80", "\x90", "\x98", "\x9c", "\x9d", "\x9e", "\x9f", "\xa0", "\xff",
	"\033]0;", "\033P", "\033P", "\033_", "\033X", "\033^", "\033\\", "\033[4h", "\033[4l", "\033[?69h\033[2;5s", "\033[?2027h",
	"\033[65535b", "\033[700;b", "\033[;700b", "\033[700:b", "\033[H", "m", "H",
	"\033[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;300b"
};

#define MAX_COLUMNS 14
#define MAX_ROWS 6
#define CLUSTERS 4096

typedef struct {
	uint32_t header[GV_HEADER_WORDS];
	uint32_t grid[MAX_COLUMNS * MAX_ROWS * GV_CELL_WORDS];
	uint8_t clusters[CLUSTERS];
} Screen;

static uint64_t randomState = 1;

static uint32_t
below(uint32_t n)
{
	randomState = randomState * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
	return (uint32_t)(randomState >> 33) % n;
}

static double
cpuMs(void)
{
	struct timespec t;

	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static gvTerm *
newTerm(int columns, int rows, int64_t *handle)
{
	void *t = NULL;

	*handle = gvTermNew(columns, rows, 8, 16, 100000);
	if (gvFind(*handle, GV_KIND_TERMINAL, &t) != 0) {
		printf("streamtest: no terminal\n");
		exit(1);
	}
	return t;
}

static void
screenOf(gvTerm *t, Screen *s)
{
	uint32_t dirty[MAX_ROWS];

	memset(s, 0, sizeof *s);
	gvTermFrame(t, s->header, s->grid, sizeof s->grid / 4, dirty, MAX_ROWS, s->clusters, CLUSTERS);
}

static void
print(const char *what, const uint8_t *stream, size_t size)
{
	size_t i;

	printf("streamtest: %s: ", what);
	for (i = 0; i < size; i++) {
		printf(stream[i] >= 32 && stream[i] < 127 ? "%c" : "\\x%02x", stream[i]);
	}
	printf("\n");
}

/* Feeds in pieces, slice by slice; answers the time of the slowest */
static double
feedSlices(gvTerm *t, const uint8_t *stream, size_t size, long *parts)
{
	double slowest = 0;
	size_t at = 0;

	while (at < size) {
		size_t piece = 1 + below(9), n;
		double before = cpuMs(), ms;

		n = gvFeed(t, stream + at, piece < size - at ? piece : size - at, 0);
		ms = cpuMs() - before;
		slowest = ms > slowest ? ms : slowest;
		*parts += n == 0;
		at += n;
	}
	return slowest;
}

/* The same in a terminal of one column that holds a wide character.  What goes
 * before the stream is not timed. */
static double
feedNarrow(int rows, const uint8_t *stream, size_t size, long *parts)
{
	int64_t h;
	gvTerm *t = newTerm(1, rows, &h);
	double slowest;

	gvFeed(t, (const uint8_t *)"\xe4\xb8\xad", 3, INT64_MAX);
	slowest = feedSlices(t, stream, size, parts);
	gvRelease(h);
	return slowest;
}

int
main(int argc, char **argv)
{
	const long streams = argc > 1 ? atol(argv[1]) : 1000;
	const int limited = argc > 2 && strcmp(argv[2], "limit") == 0;
	static uint8_t stream[8000];
	static Screen ours, theirs;
	gvHost host = { .seed = 1 };
	long i, parts = 0, failures = 0;
	double slowest = 0;

	gvEngineInit(&host);
	for (i = 0; i < streams; i++) {
		const int columns = 1 + (int)below(MAX_COLUMNS), rows = 1 + (int)below(MAX_ROWS);
		int64_t h[2];
		gvTerm *fed = newTerm(columns, rows, &h[0]), *direct = newTerm(columns, rows, &h[1]);
		uint32_t left = 1 + below(40);
		size_t size = 0;
		uint64_t random;
		double ms;
		int misses = 0;

		while (left-- > 0) {
			const char *piece = pieces[below(sizeof pieces / sizeof pieces[0])];

			memcpy(stream + size, piece, strlen(piece));
			size += strlen(piece);
		}
		feedSlices(fed, stream, size, &parts);
		/* (the library's terminal is the first member of a gvTerm) */
		ghostty_terminal_vt_write(*(GhosttyTerminal *)(void *)direct, stream, size);
		screenOf(fed, &ours);
		screenOf(direct, &theirs);
		if (memcmp(&ours, &theirs, sizeof ours) != 0 && failures++ < 5) {
			print("another screen than the library's", stream, size);
		}
		random = randomState;
		do {
			randomState = random;	/* the same pieces again */
			ms = feedNarrow(rows, stream, size, &parts);
			slowest = ms > slowest ? ms : slowest;
		} while (limited && againAfter(ms, 25, "a slice", &misses));
		if (misses == LIMIT_RUNS && failures++ < 5) {
			print("a slow slice", stream, size);
		}
		gvReleaseAll();
	}
	printf("streamtest: %ld streams, %ld parts of repeats, slowest slice %.2f ms, %ld failures\n", streams, parts, slowest, failures);
	return failures != 0;
}
