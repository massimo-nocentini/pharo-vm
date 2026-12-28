/* enginetest.c -- tests of the GhosttyPlugin's engine without a VM
 * (run-c-tests.sh, lane engine).  Prints the slowest calls of the floods;
 * with the argument "limit" a call of gvFeed over 25 ms of CPU fails, when
 * three runs of the flood have one (limit.h; the sanitizer build only prints).
 *
 * The engine's files are compiled with malloc, calloc and realloc renamed to
 * the functions below, which can fail; the library keeps its own. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gvEngine.h"
#include "limit.h"

static long checks, failures;

static void
check(int ok, int line, const char *format, ...)
{
	va_list args;

	checks++;
	if (ok) {
		return;
	}
	failures++;
	printf("enginetest.c:%d: ", line);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}

#define CHECK(c) check(c, __LINE__, "%s", #c)
#define CHECKF(c, ...) check(c, __LINE__, __VA_ARGS__)


/*** Memory that ends ***/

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


/*** Helpers ***/

#define FOREVER INT64_MAX

static uint64_t randomState = 42;

static uint32_t
below(uint32_t n)
{
	randomState = randomState * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
	return (uint32_t)(randomState >> 33) % n;
}

static gvTerm *
termOf(int64_t handle)
{
	void *t = NULL;

	CHECKF(gvFind(handle, GV_KIND_TERMINAL, &t) == 0, "handle %lld", (long long)handle);
	if (t == NULL) {
		exit(1);
	}
	return t;
}

static gvTerm *
newTerm(int columns, int rows, int64_t *handle)
{
	*handle = gvTermNew(columns, rows, 8, 16, 10000000);
	CHECKF(*handle > 0, "gvTermNew answered %lld", (long long)*handle);
	return termOf(*handle);
}

static void
feed(gvTerm *t, const char *s)
{
	CHECK(gvFeed(t, (const uint8_t *)s, strlen(s), FOREVER) == strlen(s));
}

/* A frame in buffers of its own exact size */
typedef struct {
	uint32_t header[GV_HEADER_WORDS];
	uint32_t *grid, *dirty;
	uint8_t *clusters;
	size_t cells, rows, clusterSize;
} Frame;

static void
frameInit(Frame *f, size_t columns, size_t rows, size_t clusterSize)
{
	f->cells = columns * rows;
	f->rows = rows;
	f->clusterSize = clusterSize;
	f->grid = calloc(f->cells * GV_CELL_WORDS, 4);
	f->dirty = calloc(rows, 4);
	f->clusters = calloc(1, clusterSize != 0 ? clusterSize : 1);	/* (the padding is not written) */
}

static void
frameFree(Frame *f)
{
	free(f->grid);
	free(f->dirty);
	free(f->clusters);
}

static int
frame(gvTerm *t, Frame *f)
{
	return gvTermFrame(t, f->header, f->grid, f->cells * GV_CELL_WORDS, f->dirty, f->rows, f->clusters, f->clusterSize);
}

static int
replyIs(gvTerm *t, const char *expected)
{
	uint8_t out[256];
	size_t n = gvTermTakeReply(t, out, sizeof out);

	return n == strlen(expected) && memcmp(out, expected, n) == 0;
}


/*** Handles ***/

static void
testHandles(void)
{
	static int64_t h[300];
	void *t;
	int64_t first, again;
	int i;

	first = gvTermNew(10, 4, 8, 16, 0);
	CHECK(first >= (INT64_C(1) << 56) && first < (INT64_C(1) << 60));
	CHECK(gvLive(GV_KIND_TERMINAL) == 1);
	CHECK(gvFind(first, GV_KIND_TERMINAL, &t) == 0);
	CHECK(gvFind(first, GV_KIND_PTY, &t) == GV_E_KIND);
	CHECK(gvFind(first ^ (INT64_C(3) << 57), GV_KIND_PTY, &t) == GV_E_NOTFOUND);	/* another kind's, forged */
	CHECK(gvFind(0, GV_KIND_TERMINAL, &t) == GV_E_KIND);
	CHECK(gvFind(-1, GV_KIND_TERMINAL, &t) == GV_E_KIND);
	CHECK(gvFind(INT64_MAX, GV_KIND_TERMINAL, &t) == GV_E_KIND);
	CHECK(gvFind(INT64_MIN, GV_KIND_TERMINAL, &t) == GV_E_KIND);
	CHECK(gvFind(first + (INT64_C(1) << 40), GV_KIND_TERMINAL, &t) == GV_E_NOTFOUND);	/* nonce */
	CHECK(gvFind(first ^ (1 << 20), GV_KIND_TERMINAL, &t) == GV_E_NOTFOUND);		/* generation */
	CHECK(gvFind(first + 1, GV_KIND_TERMINAL, &t) == GV_E_NOTFOUND);			/* index */
	CHECK(gvFind(first | 0xFFFFF, GV_KIND_TERMINAL, &t) == GV_E_NOTFOUND);
	CHECK(gvRelease(5) == GV_E_KIND);
	CHECK(gvRelease(first) == 0);
	CHECK(gvRelease(first) == GV_E_NOTFOUND);
	CHECK(gvFind(first, GV_KIND_TERMINAL, &t) == GV_E_NOTFOUND);
	CHECK(gvLive(GV_KIND_TERMINAL) == 0);
	/* the table grows, and the slots are used again under other handles */
	for (i = 0; i < 300; i++) {
		h[i] = gvTermNew(2, 2, 8, 16, 0);
		CHECK(h[i] > 0 && h[i] != first);
	}
	for (i = 0; i < 300; i++) {
		CHECK(gvFind(h[i], GV_KIND_TERMINAL, &t) == 0);
	}
	CHECK(gvLive(GV_KIND_TERMINAL) == 300);
	CHECK(gvReleaseAll() == 300);
	CHECK(gvLive(GV_KIND_TERMINAL) == 0);
	again = gvTermNew(2, 2, 8, 16, 0);
	for (i = 0; i < 300; i++) {
		CHECK(gvFind(h[i], GV_KIND_TERMINAL, &t) == GV_E_NOTFOUND);
	}
	CHECK(gvRelease(again) == 0);
	CHECK(gvReleaseAll() == 0);
}

static void
testLimits(void)
{
	int64_t h;
	gvTerm *t = newTerm(80, 24, &h);

	CHECK(gvTermNew(0, 24, 8, 16, 0) == GV_E_ARGUMENT);
	CHECK(gvTermNew(80, 65536, 8, 16, 0) == GV_E_ARGUMENT);
	CHECK(gvTermNew(80, 24, 0, 16, 0) == GV_E_ARGUMENT);
	CHECK(gvTermNew(80, 24, 8, 65536, 0) == GV_E_ARGUMENT);
	CHECK(gvTermNew(65535, 65535, 8, 16, 0) == GV_E_LIMIT);
	CHECK(gvTermNew(513, 256, 8, 16, 0) == GV_E_LIMIT);
	CHECK(gvTermResize(t, 513, 256, 8, 16) == GV_E_LIMIT);
	CHECK(gvTermResize(t, 80, 0, 8, 16) == GV_E_ARGUMENT);
	CHECK(gvTermResize(t, 512, 256, 65535, 65535) == 0);
	CHECK(gvTermResize(t, 640, 180, 8, 16) == 0);	/* a 5K screen */
	CHECK(gvTermResize(t, 65535, 2, 8, 16) == 0);
	CHECK(gvTermResize(t, 2, 65535, 8, 16) == 0);
	CHECK(gvTermResize(t, 1, 1, 1, 1) == 0);
	CHECK(gvRelease(h) == 0);
}

/* Without C memory for the engine's own objects nothing is made, nothing leaks
 * and nothing crashes.  (The library keeps its memory here: when that ends
 * while a terminal is fed, libghostty-vt 1.1.0 can crash, docs/Ghostty.md.) */
static void
testNoMemory(void)
{
	uint64_t dropped = gvRepliesDropped();
	uint8_t out[32];
	int64_t h;
	gvTerm *t;

	gvReleaseAll();
	allocationsLeft = 0;		/* the table */
	CHECK(gvTermNew(80, 24, 8, 16, 0) == GV_E_NOMEM);
	allocationsLeft = 1;		/* the terminal */
	CHECK(gvTermNew(80, 24, 8, 16, 0) == GV_E_NOMEM);
	allocationsLeft = -1;
	CHECK(gvLive(GV_KIND_TERMINAL) == 0);
	t = newTerm(80, 24, &h);
	allocationsLeft = 0;
	feed(t, "\033[6n");
	CHECK(gvTermPaste(t, (const uint8_t *)"a", 1, out, sizeof out) == GV_E_NOMEM);
	allocationsLeft = -1;
	CHECK(replyIs(t, ""));
	CHECK(gvRepliesDropped() == dropped + 1);
	feed(t, "\033[6n");
	CHECK(replyIs(t, "\033[1;1R"));
	CHECK(gvRelease(h) == 0);
}


/*** Frames ***/

static void
testFrame(void)
{
	int64_t h;
	gvTerm *t = newTerm(80, 24, &h);
	uint32_t *g, i, seen = 0;
	Frame f, small;

	frameInit(&f, 80, 24, 256);
	g = f.grid;
	feed(t, "\033[1;31mRED\033[0m \033[7minv\033[0m e\xcc\x81 \xe4\xb8\xad.");
	CHECK(frame(t, &f) == 24);
	CHECK(f.header[GV_H_DIRTY] == 24 && f.header[GV_H_COLUMNS] == 80 && f.header[GV_H_ROWS] == 24);
	for (i = 0; i < 24; i++) {
		seen += f.dirty[i] == i;
	}
	CHECK(seen == 24);
	CHECK(g[0] == 'R' && (g[3] & 1) != 0 && g[1] != f.header[GV_H_FOREGROUND]);
	/* inverse is already in the colours */
	CHECK(g[4 * 4 + 1] == f.header[GV_H_BACKGROUND] && g[4 * 4 + 2] == f.header[GV_H_FOREGROUND]);
	CHECK((g[4 * 4 + 3] & GV_ATTR_OWN_BACKGROUND) != 0);
	CHECK((g[8 * 4 + 3] & GV_ATTR_CLUSTER) != 0);
	CHECK(f.header[GV_H_CLUSTER_BYTES] == 12);
	CHECK(((uint32_t *)(void *)f.clusters)[0] == 8 && ((uint32_t *)(void *)f.clusters)[1] == 3);
	CHECK(memcmp(f.clusters + 8, "e\xcc\x81", 3) == 0);
	CHECK((g[10 * 4 + 3] >> GV_ATTR_WIDE_SHIFT & 3) == 1 && (g[11 * 4 + 3] >> GV_ATTR_WIDE_SHIFT & 3) == 2);
	CHECK(g[12 * 4] == '.');
	CHECK(f.header[GV_H_CURSOR_X] == 13 && f.header[GV_H_CURSOR_Y] == 0 && f.header[GV_H_CURSOR_VISIBLE] == 1);
	CHECK(frame(t, &f) == 0);
	feed(t, "x");
	CHECK(frame(t, &f) == 1 && f.dirty[0] == 0 && g[13 * 4] == 'x');

	/* too small: the size, and nothing is consumed */
	CHECK(gvTermResize(t, 100, 30, 8, 16) == 0);
	CHECK(frame(t, &f) == -3);
	CHECK(f.header[GV_H_COLUMNS] == 100 && f.header[GV_H_ROWS] == 30 && f.header[GV_H_DIRTY] == 0);
	frameFree(&f);
	frameInit(&f, 100, 30, 0);
	CHECK(gvTermFrame(t, f.header, f.grid, 100 * 30 * 4 - 1, f.dirty, 30, f.clusters, 0) == -3);
	CHECK(gvTermFrame(t, f.header, f.grid, 100 * 30 * 4, f.dirty, 29, f.clusters, 0) == -3);
	CHECK(frame(t, &f) == 30);
	/* no room for the cluster: the cell keeps its letter */
	CHECK(f.grid[8 * 4] == 'e' && (f.grid[8 * 4 + 3] & GV_ATTR_CLUSTER) == 0 && f.header[GV_H_CLUSTER_BYTES] == 0);
	frameFree(&f);

	/* every size of the clusters' buffer: whole records only, never past its end */
	for (i = 0; i <= 40; i++) {
		uint32_t at = 0, records = 0;

		feed(t, "\033[H\033[Ke\xcc\x81o\xcc\x88\xcc\x81z\xcc\x8c");
		frameInit(&small, 100, 30, i);
		CHECK(frame(t, &small) == 1);
		CHECK(small.header[GV_H_CLUSTER_BYTES] <= i);
		while (at < small.header[GV_H_CLUSTER_BYTES]) {
			uint32_t record[2];

			memcpy(record, small.clusters + at, 8);
			CHECKF(record[0] < 3 && at + 8 + record[1] <= i, "a cluster record %u %u at %u of %u", record[0], record[1], at, i);
			CHECK((small.grid[record[0] * 4 + 3] & GV_ATTR_CLUSTER) != 0);
			at += 8 + ((record[1] + 3) & ~3u);
			records++;
		}
		/* (texts of 3, 5 and 3 bytes; the third fits where the second does not) */
		CHECKF(records == (i < 11 ? 0u : i < 23 ? 1u : i < 39 ? 2u : 3u), "%u records in %u bytes", records, i);
		frameFree(&small);
	}
	CHECK(gvRelease(h) == 0);
}

static void
testState(void)
{
	int64_t h;
	gvTerm *t = newTerm(20, 5, &h);
	const uint8_t *title = NULL;
	uint8_t one[4];
	Frame f;

	frameInit(&f, 20, 5, 64);
	CHECK(gvTermTitle(t, &title) == 0);
	feed(t, "\033]0;caff\xc3\xa8\a\a");
	CHECK(gvTermTitle(t, &title) == 6 && memcmp(title, "caff\xc3\xa8", 6) == 0);
	CHECK(gvTermSetColors(t, 0x123456, 0xFEDCBA) == 0);
	CHECK(frame(t, &f) == 5);
	CHECK(f.header[GV_H_TITLES] == 1 && f.header[GV_H_BELLS] == 1);
	CHECK(f.header[GV_H_FOREGROUND] == 0x123456 && f.header[GV_H_BACKGROUND] == 0xFEDCBA && f.grid[2] == 0xFEDCBA);
	CHECK(f.header[GV_H_ALTERNATE] == 0 && f.header[GV_H_MOUSE] == 0 && f.header[GV_H_CURSOR_COLOR] == GV_NO_COLOR);
	feed(t, "\033[?1049h\033[?1000h\033[?25l\033[4 q");
	CHECK(frame(t, &f) >= 0);
	CHECK(f.header[GV_H_ALTERNATE] == 1 && f.header[GV_H_MOUSE] == 1 && f.header[GV_H_CURSOR_VISIBLE] == 0);
	CHECK(f.header[GV_H_CURSOR_STYLE] == 2);
	feed(t, "\033[?1049l");

	CHECK(!gvTermIsHeld(t));
	feed(t, "\033[?2026h");
	CHECK(gvTermIsHeld(t));
	feed(t, "\033[?2026l");
	CHECK(!gvTermIsHeld(t));

	/* history */
	feed(t, "1\r\n2\r\n3\r\n4\r\n5\r\n6\r\n7\r\n8\r\n9");
	CHECK(frame(t, &f) >= 0);
	CHECK(f.header[GV_H_SCROLL_TOTAL] == 9 && f.header[GV_H_SCROLL_OFFSET] == 4 && f.header[GV_H_SCROLL_LENGTH] == 5);
	CHECK(gvTermScroll(t, -2) == 0);
	CHECK(frame(t, &f) == 5 && f.header[GV_H_SCROLL_OFFSET] == 2 && f.grid[0] == '3');
	CHECK(gvTermScroll(t, INT64_MIN) == 0);
	CHECK(frame(t, &f) == 5 && f.header[GV_H_SCROLL_OFFSET] == 0);
	CHECK(gvTermScroll(t, INT64_MAX) == 0);
	CHECK(frame(t, &f) == 5 && f.header[GV_H_SCROLL_OFFSET] == 4);
	CHECK(gvTermScroll(t, -1) == 0 && gvTermScrollToBottom(t) == 0);
	CHECK(frame(t, &f) >= 0 && f.header[GV_H_SCROLL_OFFSET] == 4);

	/* replies: in pieces, and the size in cells and pixels */
	feed(t, "\033[6n");
	CHECK(gvTermTakeReply(t, one, 0) == 0);
	CHECK(gvTermTakeReply(t, one, 4) == 4 && memcmp(one, "\033[5;", 4) == 0);
	CHECK(replyIs(t, "2R"));
	CHECK(replyIs(t, ""));
	feed(t, "\033[18t\033[14t");
	CHECK(replyIs(t, "\033[8;5;20t\033[4;80;160t"));

	/* a Kitty image, and the question whether there are any: no answer */
	feed(t, "\033_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\033\\");
	CHECK(replyIs(t, ""));
	frameFree(&f);
	CHECK(gvRelease(h) == 0);
}

/* Feeds, and sees all rows with these colours, also in cells that nobody touched */
static int
allRowsHave(gvTerm *t, Frame *f, const char *output, uint32_t foreground, uint32_t background)
{
	size_t i;

	feed(t, output);
	if (frame(t, f) != (int)f->rows || f->header[GV_H_FOREGROUND] != foreground || f->header[GV_H_BACKGROUND] != background) {
		return 0;
	}
	for (i = 0; i < f->cells; i++) {
		if (f->grid[i * 4 + 1] != foreground || f->grid[i * 4 + 2] != background) {
			return 0;
		}
	}
	for (i = 0; i < f->rows; i++) {
		if (f->dirty[i] != i) {
			return 0;
		}
	}
	return f->grid[0] == 'a' && frame(t, f) == 0;
}

/* A program changes the default colours, one of them or both, and takes that back */
static void
testDefaultColours(void)
{
	int64_t h;
	gvTerm *t = newTerm(20, 5, &h);
	uint32_t *cell;
	Frame f, small;

	frameInit(&f, 20, 5, 64);
	frameInit(&small, 20, 4, 64);
	CHECK(allRowsHave(t, &f, "abc", 0xFFFFFF, 0));
	CHECK(allRowsHave(t, &f, "\033]11;#203040\a", 0xFFFFFF, 0x203040));
	CHECK(allRowsHave(t, &f, "\033]111\a", 0xFFFFFF, 0));
	CHECK(allRowsHave(t, &f, "\033]10;#80ff80\a", 0x80FF80, 0));
	CHECK(allRowsHave(t, &f, "\033]11;#203040\a", 0x80FF80, 0x203040));
	CHECK(allRowsHave(t, &f, "\033[?5h", 0x203040, 0x80FF80));
	CHECK(allRowsHave(t, &f, "\033[?5l", 0x80FF80, 0x203040));
	CHECK(allRowsHave(t, &f, "\033]111\a", 0x80FF80, 0));
	CHECK(allRowsHave(t, &f, "\033]110\a", 0xFFFFFF, 0));
	CHECK(allRowsHave(t, &f, "\033[?5h", 0, 0xFFFFFF));
	CHECK(allRowsHave(t, &f, "\033[?5l", 0xFFFFFF, 0));
	/* a frame that found no room does not count */
	feed(t, "\033]11;#203040\a");
	CHECK(frame(t, &small) == -3);
	CHECK(allRowsHave(t, &f, "", 0xFFFFFF, 0x203040));
	/* the same colour once more changes nothing, and one that goes before the frame neither */
	feed(t, "\033]11;#203040\a\033]11;#ff0000\a\033]11;#203040\a");
	CHECK(frame(t, &f) == 0);
	/* cells keep colours of their own, and inverse ones have the others the wrong way round */
	feed(t, "\033[2;1H\033[38;2;1;2;3mb\033[0;48;2;4;5;6mc\033[0;7md\033[0m\033]10;#000080\a\033]11;#80ff80\a");
	CHECK(frame(t, &f) == 5);
	cell = f.grid + 20 * 4;
	CHECK(cell[1] == 0x010203 && cell[2] == 0x80FF80);
	CHECK(cell[5] == 0x000080 && cell[6] == 0x040506);
	CHECK(cell[9] == 0x80FF80 && cell[10] == 0x000080);
	/* and who asks is told */
	CHECK(replyIs(t, ""));
	feed(t, "\033]10;?\a\033]11;?\a\033]110\a\033]111\a\033]10;?\a\033]11;?\a");
	CHECK(replyIs(t, "\033]10;rgb:0000/0000/8080\a\033]11;rgb:8080/ffff/8080\a\033]10;rgb:ffff/ffff/ffff\a\033]11;rgb:0000/0000/0000\a"));
	/* the image's own defaults */
	CHECK(gvTermSetColors(t, 0x111111, 0xEEEEEE) == 0);
	feed(t, "\033[2;1H\033[K");
	CHECK(allRowsHave(t, &f, "", 0x111111, 0xEEEEEE));
	frameFree(&f);
	frameFree(&small);
	CHECK(gvRelease(h) == 0);
}


/*** Input ***/

static int
encoded(int64_t n, const uint8_t *out, const char *expected)
{
	return n == (int64_t)strlen(expected) && memcmp(out, expected, (size_t)n) == 0;
}

static void
testInput(void)
{
	int64_t h;
	gvTerm *t = newTerm(80, 24, &h);
	static uint8_t out[512];
	const uint8_t *none = (const uint8_t *)"";

	/* keys: 22 is C, 78 the up arrow, 21 B; modifiers 2 control, 4 alt */
	CHECK(encoded(gvTermKey(t, 1, 22, 2, 0, none, 0, 'c', out, 256), out, "\003"));
	CHECK(encoded(gvTermKey(t, 1, 78, 0, 0, none, 0, 0, out, 256), out, "\033[A"));
	feed(t, "\033[?1h");
	CHECK(encoded(gvTermKey(t, 1, 78, 0, 0, none, 0, 0, out, 256), out, "\033OA"));
	CHECK(gvTermKey(t, 1, 78, 0, 0, none, 0, 0, out, 2) == -3);
	CHECK(encoded(gvTermKey(t, 1, 21, 4, 0, (const uint8_t *)"b", 1, 'b', out, 256), out, "\033b"));
	CHECK(gvTermKey(t, 0, 21, 0, 0, (const uint8_t *)"b", 1, 'b', out, 256) == 0);
	CHECK(gvTermKey(t, 3, 21, 0, 0, none, 0, 0, out, 256) == GV_E_ARGUMENT);
	CHECK(gvTermKey(t, 1, 176, 0, 0, none, 0, 0, out, 256) == GV_E_ARGUMENT);
	CHECK(gvTermKey(t, 1, 175, 0, 0, none, 0, 0, out, 256) >= 0);

	/* mouse */
	CHECK(gvTermMouse(t, 0, 1, 0, 1, 20, 40, out, 256) == 0);
	feed(t, "\033[?1000h\033[?1006h");
	CHECK(encoded(gvTermMouse(t, 0, 1, 0, 1, 20, 40, out, 256), out, "\033[<0;3;3M"));
	CHECK(encoded(gvTermMouse(t, 1, 1, 0, 0, 1e6, -1e6, out, 256), out, "\033[<0;80;1m"));
	CHECK(gvTermMouse(t, 0, 1, 0, 1, 20, 40, out, 3) == -3);
	CHECK(gvTermMouse(t, 3, 1, 0, 1, 20, 40, out, 256) == GV_E_ARGUMENT);
	CHECK(gvTermMouse(t, 0, 12, 0, 1, 20, 40, out, 256) == GV_E_ARGUMENT);
	CHECK(gvTermMouse(t, 0, 1, 0, 1, NAN, 40, out, 256) == GV_E_ARGUMENT);
	CHECK(gvTermMouse(t, 0, 1, 0, 1, 20, INFINITY, out, 256) == GV_E_ARGUMENT);
	CHECK(gvTermMouse(t, 0, 1, 0, 1, -1e300, 40, out, 256) == GV_E_ARGUMENT);
	feed(t, "\033[?1003h\033[?1016h");	/* pixels, which are ints in the library */
	CHECK(encoded(gvTermMouse(t, 2, 0, 0, 1, 16777216.0, -16777216.0, out, 256), out, "\033[<35;16777216;-16777216M"));
	/* mode 1005 says a cell as one character, and cells 55264 on would be surrogates */
	feed(t, "\033[?1016l\033[?1006l\033[?1005h");
	CHECK(gvTermResize(t, 2, 65535, 1, 1) == 0);
	CHECK(encoded(gvTermMouse(t, 0, 1, 0, 1, 1, 2014, out, 256), out, "\033[M \"\xdf\xbf"));
	CHECK(gvTermMouse(t, 0, 1, 0, 1, 1, 2015, out, 256) == 0);
	CHECK(gvTermMouse(t, 0, 1, 0, 1, 1, 55300, out, 256) == 0);

	/* paste and focus, only as the program asked */
	CHECK(encoded(gvTermPaste(t, (const uint8_t *)"ab", 2, out, 14), out, "ab"));
	feed(t, "\033[?2004h");
	CHECK(encoded(gvTermPaste(t, (const uint8_t *)"ab", 2, out, 14), out, "\033[200~ab\033[201~"));
	CHECK(gvTermPaste(t, (const uint8_t *)"ab", 2, out, 13) == -3);
	CHECK(encoded(gvTermPaste(t, none, 0, out, 12), out, "\033[200~\033[201~"));
	CHECK(gvTermFocus(t, 1, out, 256) == 0);
	feed(t, "\033[?1004h");
	CHECK(encoded(gvTermFocus(t, 1, out, 256), out, "\033[I"));
	CHECK(encoded(gvTermFocus(t, 0, out, 256), out, "\033[O"));
	CHECK(gvTermFocus(t, 0, out, 2) == -3);
	CHECK(gvRelease(h) == 0);
}

/* A program that asks and never reads: the replies stop at their limit, none
 * is cut in two, and there is room again once they were taken */
static void
testReplyLimit(void)
{
	int64_t h;
	gvTerm *t = newTerm(80, 24, &h);
	uint64_t dropped = gvRepliesDropped();
	static uint8_t out[2 * GV_MAX_REPLY];
	size_t n, i;

	for (i = 0; i < 30000; i++) {
		CHECK(gvFeed(t, (const uint8_t *)"\033[6n\033[c", 7, FOREVER) == 7);
	}
	n = gvTermTakeReply(t, out, sizeof out);
	CHECKF(n <= GV_MAX_REPLY && n > GV_MAX_REPLY - 64, "%zu bytes of replies", n);
	CHECK(out[0] == '\033' && (out[n - 1] == 'R' || out[n - 1] == 'c'));
	CHECK(gvRepliesDropped() > dropped);
	feed(t, "\033[6n");
	CHECK(replyIs(t, "\033[1;1R"));
	CHECK(gvRelease(h) == 0);
}


/*** Slices ***/

/* Follows the escape sequences of a stream (ESC [ ... final, or ESC and one
 * byte) and counts those that end */
typedef struct { int state; } Follower;

static int
sequencesEnded(Follower *f, const uint8_t *p, size_t n)
{
	int ended = 0;
	size_t i;

	for (i = 0; i < n; i++) {
		uint8_t c = p[i];

		if (c == 0x1b) {
			f->state = 1;
		} else if (f->state == 1) {
			f->state = c == '[' ? 2 : 0;
			ended += c != '[';
		} else if (f->state == 2 && c >= 0x40) {
			f->state = 0;
			ended++;
		}
	}
	return ended;
}

/* However the stream is cut, a slice (a call whose time is over) holds at
 * most 256 bytes and the end of at most one sequence, and the screen is that
 * of the stream fed at once */
static void
testSlices(void)
{
	static const char *const parts[] = {
		"\033[?3h", "\033[?3l", "\033c", "\033[31m", "\033[65535b", "plain text ", "\r\n", "\033[1;2;3;4;5;6;7;8;9m",
		"\033[38;2;1;2;3m", "\033#8", "\033[H", "\xe4\xb8\xad",
		/* longer than a slice */
		"................................................................................................................"
		"................................................................................................................"
		"................................................................................................................"
	};
	static uint8_t stream[20000];
	int round, worst = 0, none = 0;
	size_t largest = 0;

	for (round = 0; round < 40; round++) {
		int64_t h1, h2;
		gvTerm *t = newTerm(20, 5, &h1), *whole = newTerm(20, 5, &h2);
		size_t n = 0, at = 0;
		Follower follower = { 0 };
		Frame a, b;

		while (n < sizeof stream - 400) {
			const char *p = parts[below(round % 2 ? 13 : 5)];

			memcpy(stream + n, p, strlen(p));
			n += strlen(p);
		}
		while (at < n) {
			size_t piece = 1 + below(round % 4 < 2 ? 7 : 3000);
			size_t fed = 0;

			if (piece > n - at) {
				piece = n - at;
			}
			while (fed < piece) {
				size_t k = gvFeed(t, stream + at + fed, piece - fed, 0);
				int ended = sequencesEnded(&follower, stream + at + fed, k);

				CHECK(k <= 256);
				none = k == 0 ? none + 1 : 0;	/* a part of a repeat: 248 of 65535 */
				CHECK(none <= 264);
				if (none > 264) {
					return;
				}
				worst = ended > worst ? ended : worst;
				largest = k > largest ? k : largest;
				fed += k;
			}
			at += piece;
		}
		CHECK(gvFeed(whole, stream, n, FOREVER) == n);
		frameInit(&a, 20, 5, 1000);
		frameInit(&b, 20, 5, 1000);
		CHECK(frame(t, &a) == 5 && frame(whole, &b) == 5);
		CHECK(memcmp(a.header, b.header, sizeof a.header) == 0);
		CHECK(memcmp(a.grid, b.grid, 20 * 5 * 16) == 0);
		frameFree(&a);
		frameFree(&b);
		CHECK(gvRelease(h1) == 0 && gvRelease(h2) == 0);
	}
	CHECKF(worst == 1, "a slice ends %d sequences", worst);
	printf("slices: at most %zu bytes and %d sequence\n", largest, worst);
	{
		/* the premise: no sequence starts without an ESC (U+009B is a character here) */
		int64_t h;
		gvTerm *t = newTerm(20, 5, &h);
		Frame f;

		frameInit(&f, 20, 5, 0);
		feed(t, "a\xc2\x9b" "5b.\x9b" "5b,");
		CHECK(frame(t, &f) == 5);
		CHECK(f.grid[1 * 4] != 'a' && f.grid[2 * 4] != 'a' && f.header[GV_H_CURSOR_X] < 12);
		frameFree(&f);
		CHECK(gvRelease(h) == 0);
	}
}

/* The larger the terminal, the fewer line feeds and letters in a slice */
static void
testSliceSizes(void)
{
	static const struct { int columns, rows; size_t lines, letters; } sizes[] = {
		{ 80, 24, 20, 248 }, { 120, 40, 12, 248 }, { 240, 67, 4, 136 }, { 480, 135, 1, 68 }, { 512, 256, 1, 64 },
		{ 640, 180, 1, 51 }, { 65535, 2, 1, 1 }, { 2, 65535, 1, 1 }
	};
	static uint8_t lines[600], letters[600];
	size_t i;

	for (i = 0; i < sizeof lines; i++) {
		lines[i] = i % 2 ? '\n' : 'y';
		letters[i] = 'x';
	}
	for (i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
		int64_t h;
		gvTerm *t = newTerm(sizes[i].columns, sizes[i].rows, &h);
		size_t expected = 2 * sizes[i].lines, k;

		if (expected > sizes[i].letters) {
			expected = sizes[i].letters;
		}
		k = gvFeed(t, lines, sizeof lines, 0);
		CHECKF(k == expected, "%d x %d: a slice of lines has %zu bytes", sizes[i].columns, sizes[i].rows, k);
		k = gvFeed(t, letters, sizeof letters, 0);
		CHECKF(k == sizes[i].letters, "%d x %d: a slice has %zu letters", sizes[i].columns, sizes[i].rows, k);
		CHECK(gvFeed(t, (const uint8_t *)"\v\v", 2, 0) == 1);
		CHECK(gvFeed(t, (const uint8_t *)"\f\f", 2, 0) == 1);
		CHECK(gvRelease(h) == 0);
	}
	{	/* line feeds before, inside and after a sequence: still the end of one only */
		int64_t h;
		gvTerm *t = newTerm(480, 135, &h);
		const uint8_t *s = (const uint8_t *)"a\n\033[3\n1mb\033[1m\033[2m";

		CHECK(gvFeed(t, s, 17, 0) == 2);
		CHECK(gvFeed(t, s + 2, 15, 0) == 4);
		CHECK(gvFeed(t, s + 6, 11, 0) == 3);	/* the rest of the first, up to the next ESC */
		CHECK(gvFeed(t, s + 9, 8, 0) == 4);
		CHECK(gvFeed(t, s + 13, 4, 0) == 4);
		CHECK(gvRelease(h) == 0);
	}
}

/* A long repeat is fed in parts: the screen must be that of the character
 * typed as often, in every mode, and what only looks like a repeat stays */
static void
testRepeats(void)
{
	static const char *const modes[] = {
		"", "\033[4h", "\033[?69h\033[3;11s", "\033[?2027h", "\033[?7l", "\033[?45h\033[1;44m", "\033[2;4r\033[4;5H"
	};
	static const char *const letters[] = { "a", "\xe4\xb8\xad", "e\xcc\x81", "\xf0\x9f\x87\xae" };
	static const struct { const char *text; uint32_t n; } forms[] = {
		{ "\033[%ub", 0 }, { "\033[%u;b", 0 }, { "\033[000%ub", 0 }, { "\033[%u\177b", 0 }, { "\033[3\2339\233%ub", 0 },
		{ "\033(\033[%ub", 0 }, { "\033]0;x\033[%ub", 0 }, { "\033_x\233%ub", 0 }, { "\033P1$\233%ub", 0 }, { "\033[%u;1b", 1 }, { "\033[%u;;b", 1 }, { "\033[;%ub", 1 },
		{ "\033[?%ub", 1 }, { "\033[%u b", 1 }, { "\033[%u:b", 1 }, { "\033[%u\030", 1 }, { "\033]0;[%ub\a", 1 },
		{ "\033]0;\233%ub\a", 1 }, { "\033P1:\233%ub\033\\", 1 }, { "\033Pq\233%ub\033\\", 1 }
	};
	static const uint32_t counts[] = { 255, 256, 257, 512, 1000, 3001 };
	size_t m, l, f, c, w;

	for (m = 0; m < sizeof modes / sizeof modes[0]; m++) {
		for (l = 0; l < sizeof letters / sizeof letters[0]; l++) {
			for (f = 0; f < sizeof forms / sizeof forms[0]; f++) {
				for (c = 0; c < sizeof counts / sizeof counts[0]; c++) {
					const int columns = (int)(1 + below(24));
					const char *letter = letters[l];
					const size_t last = l == 2 ? 1 : 0;	/* (the accent is not repeated: the letter is) */
					int64_t h[2];
					gvTerm *t[2];
					Frame frames[2];
					char text[64];
					uint32_t i;

					for (w = 0; w < 2; w++) {
						t[w] = newTerm(columns, 5, &h[w]);
						feed(t[w], modes[m]);
						feed(t[w], letter);
					}
					snprintf(text, sizeof text, forms[f].text, (unsigned)counts[c]);
					for (i = 0; i < strlen(text);) {	/* byte by byte, and part by part */
						i += (uint32_t)gvFeed(t[0], (const uint8_t *)text + i, 1, 0);
					}
					for (i = 0; forms[f].n == 0 && i < counts[c]; i++) {
						CHECK(gvFeed(t[1], (const uint8_t *)letter, last ? last : strlen(letter), FOREVER) > 0);
					}
					for (w = 0; w < 2; w++) {
						feed(t[w], "bz");
						frameInit(&frames[w], (size_t)columns, 5, 4096);
						CHECK(frame(t[w], &frames[w]) == 5);
						frames[w].header[GV_H_TITLES] = 0;
					}
					CHECKF(memcmp(frames[0].header, frames[1].header, sizeof frames[0].header) == 0
					    && memcmp(frames[0].grid, frames[1].grid, (size_t)columns * 5 * 16) == 0
					    && memcmp(frames[0].clusters, frames[1].clusters, frames[0].header[GV_H_CLUSTER_BYTES]) == 0,
						"a repeat differs: mode %zu, letter %zu, form %zu, %u times, %d columns", m, l, f, counts[c], columns);
					for (w = 0; w < 2; w++) {
						frameFree(&frames[w]);
						CHECK(gvRelease(h[w]) == 0);
					}
				}
			}
		}
	}
	for (m = 0; m < 2; m++) {	/* parts of 5 letters */
		static const char *const before[] = { "\033[?69h\033[2;5s\033[5999;2H", "\033[4h\033[5999;7H" };
		int64_t h[2];
		gvTerm *t[2];
		Frame frames[2];

		for (w = 0; w < 2; w++) {
			t[w] = newTerm(20, 6000, &h[w]);
			feed(t[w], before[m]);
			feed(t[w], letters[1]);
		}
		CHECK(gvFeed(t[0], (const uint8_t *)"\033[33b", 5, 0) == 4);
		for (c = 0; gvFeed(t[0], (const uint8_t *)"b", 1, 0) == 0 && c < 9; c++) {
		}
		CHECKF(c == 6, "33 letters in %zu parts and the last", c);
		for (c = 0; c < 33; c++) {
			feed(t[1], letters[1]);
		}
		for (w = 0; w < 2; w++) {
			feed(t[w], "z");
			frameInit(&frames[w], 20, 6000, 0);
			CHECK(frame(t[w], &frames[w]) == 6000);
		}
		CHECK(memcmp(frames[0].header, frames[1].header, sizeof frames[0].header) == 0);
		CHECK(memcmp(frames[0].grid, frames[1].grid, 20 * 6000 * 16) == 0);
		for (w = 0; w < 2; w++) {
			frameFree(&frames[w]);
			CHECK(gvRelease(h[w]) == 0);
		}
	}
	{	/* half of a repeat, and then other bytes */
		int64_t h;
		gvTerm *t = newTerm(80, 24, &h);
		Frame f;

		feed(t, "a\033[H\033[600");
		CHECK(gvFeed(t, (const uint8_t *)"b", 1, 0) == 0);
		feed(t, "c\033[H\033[2Jxy\033[3bz");
		frameInit(&f, 80, 24, 0);
		CHECK(frame(t, &f) == 24);
		CHECK(f.grid[0] == 'x' && f.grid[4 * 4] == 'y' && f.grid[5 * 4] == 'z' && f.grid[6 * 4] == 0);
		frameFree(&f);
		CHECK(gvRelease(h) == 0);
	}
}


/*** Floods ***/

static double
cpuMs(void)
{
	struct timespec t;

	clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
	return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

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

/* Answers the slowest call */
static double
floodOnce(int columns, int rows, const char *before, const char *name, const char *pattern, size_t piece, double milliseconds)
{
	static uint8_t data[1 << 16];
	size_t patternSize = pattern != NULL ? strlen(pattern) : 0, i;
	int64_t h;
	gvTerm *t = newTerm(columns, rows, &h);
	double slowestCall = 0, slowestSlice = 0, start, total = 0;
	uint64_t fed = 0;

	for (i = 0; i < sizeof data; i++) {
		data[i] = pattern != NULL ? (uint8_t)pattern[i % patternSize] : (uint8_t)below(256);
	}
	CHECK(gvFeed(t, history, historySize, FOREVER) == historySize);
	feed(t, "\033[?40h");
	feed(t, before);
	/* the calls as the image makes them: 64 KB, or as much as there is, in 3 ms */
	for (start = cpuMs(); cpuMs() - start < milliseconds;) {
		for (i = 0; i < sizeof data && cpuMs() - start < milliseconds;) {
			size_t n = piece < sizeof data - i ? piece : sizeof data - i, k;
			double before = cpuMs(), ms;

			k = gvFeed(t, data + i, n, gvNow() + GV_FEED_BUDGET);
			ms = cpuMs() - before;
			CHECK(k <= n);
			slowestCall = ms > slowestCall ? ms : slowestCall;
			total += ms;
			fed += k;
			i += k;
		}
		gvTermTakeReply(t, data, 0);
	}
	/* and slice by slice */
	for (start = cpuMs(); cpuMs() - start < milliseconds;) {
		for (i = 0; i < sizeof data && cpuMs() - start < milliseconds;) {
			size_t n = piece < sizeof data - i ? piece : sizeof data - i;
			double before = cpuMs(), ms;

			i += gvFeed(t, data + i, n, 0);
			ms = cpuMs() - before;
			slowestSlice = ms > slowestSlice ? ms : slowestSlice;
		}
	}
	printf("flood %-28s %9.3f MB/s, slowest slice %6.2f ms, slowest call %6.2f ms\n",
		name, (double)fed / 1e3 / total, slowestSlice, slowestCall);
	CHECK(gvRelease(h) == 0);
	return slowestCall;
}

static void
floodAt(int columns, int rows, const char *before, const char *name, const char *pattern, size_t piece, double milliseconds, int limited)
{
	const uint64_t random = randomState;
	double slowest;
	int misses = 0;

	do {
		randomState = random;	/* the same bytes again */
		slowest = floodOnce(columns, rows, before, name, pattern, piece, milliseconds);
	} while (limited && againAfter(slowest, 25, name, &misses));
	CHECKF(misses < LIMIT_RUNS, "%s: a call over 25 ms in each of %d runs", name, LIMIT_RUNS);
}

static void
flood(const char *name, const char *pattern, size_t piece, double milliseconds, int limited)
{
	floodAt(120, 40, "", name, pattern, piece, milliseconds, limited);
}

/* What scrolls or moves the cells of the screen costs as much as they do, and
 * after some lines they are gone: so the screen is filled with cell again and
 * again, which is not measured.  Answers the slowest call. */
static double
floodScreenOnce(int columns, int rows, const char *cell, const char *before, const char *name, const char *pattern, double milliseconds)
{
	static const char start[] = "\033[?69l\033[4l\033[H";
	const size_t cellSize = strlen(cell), patternSize = strlen(pattern);
	const size_t size = sizeof start - 1 + (size_t)columns * rows * cellSize;
	uint8_t *screen = malloc(size), data[4096];
	double slowest[2] = { 0, 0 }, total;	/* of the calls, and of the slices */
	size_t i;
	int64_t h;
	gvTerm *t = newTerm(columns, rows, &h);
	int slices;

	memcpy(screen, start, sizeof start - 1);
	for (i = sizeof start - 1; i < size; i += cellSize) {
		memcpy(screen + i, cell, cellSize);
	}
	for (i = 0; i < sizeof data; i++) {
		data[i] = (uint8_t)pattern[i % patternSize];
	}
	for (slices = 0; slices < 2; slices++) {
		for (total = 0; total < milliseconds;) {
			double round = 0;

			CHECK(gvFeed(t, screen, size, FOREVER) == size);
			feed(t, before);
			for (i = 0; i < sizeof data && round < milliseconds / 3;) {
				double start = cpuMs(), ms;

				i += gvFeed(t, data + i, sizeof data - i, slices ? 0 : gvNow() + GV_FEED_BUDGET);
				ms = cpuMs() - start;
				slowest[slices] = ms > slowest[slices] ? ms : slowest[slices];
				round += ms;
			}
			total += round;
		}
	}
	printf("flood %-33s full screen, slowest slice %6.2f ms, slowest call %6.2f ms\n", name, slowest[1], slowest[0]);
	free(screen);
	CHECK(gvRelease(h) == 0);
	return slowest[0];
}

static void
floodScreen(int columns, int rows, const char *cell, const char *before, const char *name, const char *pattern, double milliseconds, int limited)
{
	double slowest;
	int misses = 0;

	do {
		slowest = floodScreenOnce(columns, rows, cell, before, name, pattern, milliseconds);
	} while (limited && againAfter(slowest, 25, name, &misses));
	CHECKF(misses < LIMIT_RUNS, "%s: a call over 25 ms in each of %d runs", name, LIMIT_RUNS);
}

/* A letter with n accents */
static const char *
accents(char *into, int n)
{
	int i;

	strcpy(into, "e");
	for (i = 0; i < n; i++) {
		strcpy(into + 1 + 2 * i, "\xcc\x81");
	}
	return into;
}

/* What a resize and a switch of the columns copy: the whole history and the
 * screen.  With as many as cells of cell, and then with links.  Answers the
 * slower of the two. */
static double
reflowOnce(int columns, int rows, const char *name, const char *cell, int links)
{
	const size_t cells = links ? 60000 : 300000, most = strlen(cell) + 60;
	uint8_t *data = malloc(cells * most + 1);
	size_t size = 0, i;
	int64_t h;
	gvTerm *t = newTerm(columns, rows, &h);
	Frame f;
	double start, resize, switches, read;

	for (i = 0; i < cells; i++) {
		size += (size_t)(links
			? sprintf((char *)data + size, "\033]8;;%s%d\033\\%30d", cell, (int)i, (int)i)
			: sprintf((char *)data + size, "%s", cell));
	}
	CHECK(gvFeed(t, data, size, FOREVER) == size);
	free(data);
	frameInit(&f, (size_t)columns, (size_t)rows, (size_t)columns * rows * 64);
	start = cpuMs();
	CHECK(frame(t, &f) == rows);
	read = cpuMs() - start;
	frameFree(&f);
	start = cpuMs();
	CHECK(gvTermResize(t, columns - 1, rows, 8, 16) == 0);
	resize = cpuMs() - start;
	feed(t, "\033[?40h");
	start = cpuMs();
	gvFeed(t, (const uint8_t *)"\033[?3h", 5, 0);
	switches = cpuMs() - start;
	printf("reflow %-27s %3d x %3d: a resize %6.1f ms, 132 columns %6.1f ms, a frame %5.1f ms\n",
		name, columns, rows, resize, switches, read);
	CHECK(gvRelease(h) == 0);
	return resize > switches ? resize : switches;
}

static void
reflow(int columns, int rows, const char *name, const char *cell, int links, int limited)
{
	double slowest;
	int misses = 0;

	do {
		slowest = reflowOnce(columns, rows, name, cell, links);
	} while (limited && againAfter(slowest, 250, name, &misses));
	/* (without the patch of the library: 0.5 to 5 s, and 65 ms for a frame) */
	CHECKF(misses < LIMIT_RUNS, "%s: a resize or a switch over 250 ms in each of %d runs", name, LIMIT_RUNS);
}

/* The cost of a cell with many code points, and that it has an end */
static void
testClusters(int limited)
{
	static const int sizes[][2] = { { 80, 24 }, { 120, 40 }, { 480, 135 }, { 640, 180 } };
	static const char family[] = "\xf0\x9f\x91\xa8\xe2\x80\x8d";	/* a man, and a joiner */
	const double ms = limited ? 200 : 30;
	char pattern[200], uri[700], name[40];
	int64_t h;
	gvTerm *t = newTerm(100, 30, &h);
	Frame f;
	size_t i;

	frameInit(&f, 100, 30, 100 * 30 * 64);
	feed(t, accents(pattern, 70));
	feed(t, "x\r\n\033[?2027h");
	/* the longest emoji there is, a kiss with two tones of skin */
	feed(t, "\xf0\x9f\x91\xa8\xf0\x9f\x8f\xbb\xe2\x80\x8d\xe2\x9d\xa4\xef\xb8\x8f\xe2\x80\x8d\xf0\x9f\x92\x8b\xe2\x80\x8d\xf0\x9f\x91\xa8\xf0\x9f\x8f\xbfx\r\n");
	for (i = 0; i < 100; i++) {
		feed(t, family);
	}
	CHECK(frame(t, &f) == 30);
	CHECKF(((uint32_t *)(void *)f.clusters)[1] == 1 + 16 * 2, "%u bytes", ((uint32_t *)(void *)f.clusters)[1]);
	CHECK(f.grid[GV_CELL_WORDS] == 'x');
	CHECK(((uint32_t *)(void *)(f.clusters + 44))[0] == 100 && ((uint32_t *)(void *)(f.clusters + 44))[1] == 35);
	CHECK(f.grid[102 * GV_CELL_WORDS] == 'x');
	/* 9 men and 8 joiners, and what follows is another family */
	CHECK(((uint32_t *)(void *)(f.clusters + 88))[0] == 200 && ((uint32_t *)(void *)(f.clusters + 88))[1] == 60);
	frameFree(&f);
	CHECK(gvRelease(h) == 0);

	memset(uri, 'u', sizeof uri);
	memcpy(uri, "http://h/", 9);
	uri[sizeof uri - 1] = 0;
	for (i = 0; i < sizeof sizes / sizeof *sizes; i++) {
		const int columns = sizes[i][0], rows = sizes[i][1];

		sprintf(name, "40 accents, %dx%d", columns, rows);
		floodAt(columns, rows, "", name, accents(pattern, 40), 1 << 16, ms, limited);
		sprintf(name, "10 accents, %dx%d", columns, rows);
		floodAt(columns, rows, "", name, accents(pattern, 10), 1 << 16, ms, limited);
		sprintf(name, "endless family, %dx%d", columns, rows);
		floodAt(columns, rows, "\033[?2027h", name, family, 1 << 16, ms, limited);
		reflow(columns, rows, "40 accents", accents(pattern, 40), 0, limited);
		reflow(columns, rows, "links of 700 bytes", uri, 1, limited);
	}
}

static void
testFloods(int limited)
{
	const double ms = limited ? 400 : 100;

	makeHistory();
	flood("yes", "y\r\n", 1 << 16, ms, limited);
	flood("plain text", "abcdefghijklmnopqrstuvwxyz", 1 << 16, ms, limited);
	flood("a colour per letter", "\033[38;2;1;2;3mx\033[48;2;9;8;7my", 1 << 16, ms, limited);
	flood("random bytes", NULL, 1 << 16, ms, limited);
	flood("colours and clears", "\033[41m\033[2J\033[H\033[42mx\033[K", 1 << 16, ms, limited);
	flood("repeat 65535", "a\033[65535b", 1 << 16, ms, limited);
	flood("full reset", "\033c", 1 << 16, ms, limited);
	flood("80/132 columns", "\033[?3h\033[?3l", 1 << 16, ms, limited);
	flood("80/132 columns, 2 bytes", "\033[?3h\033[?3l", 2, ms, limited);
	flood("80/132, many parameters", "\033[?3;3;3;3;3;3;3;3h\033[?3;3;3;3;3;3;3;3l", 1 << 16, ms, limited);
	flood("queries", "\033[6n\033[c", 1 << 16, ms, limited);
	/* repeats where one letter is slowest, in terminals of other sizes too */
	floodAt(120, 40, "\033[?69h\033[2;30s", "repeat, margins", "\xf0\x9f\x87\xae\033[65535b", 1 << 16, ms, limited);
	floodAt(480, 135, "\033[?69h\033[2;30s", "repeat, margins, 480x135", "\xf0\x9f\x87\xae\033[65535;b", 1 << 16, ms, limited);
	floodAt(1300, 100, "\033[?69h\033[2;30s", "repeat, margins, 1300x100", "\xf0\x9f\x87\xae\033[65535b", 1 << 16, ms, limited);
	floodAt(1300, 100, "\033[4h", "repeat, inserting, 1300x100", "a\033[65535b", 1 << 16, ms, limited);
	floodAt(1, 40, "", "repeat, wide, 1x40", "\xe4\xb8\xad\033[65535b", 1 << 16, ms, limited);
	floodAt(3, 100, "", "repeat, wide, 3x100", "\033[38;2;1;2;3m\xe4\xb8\xad\033[65535b", 1 << 16, ms, limited);
	testClusters(limited);
	free(history);
	/* line feeds and letters that move cells: as many as a slice had without
	 * regard to the size took 30 to 600 ms */
	floodScreen(120, 40, "e\xcc\x81", "\033[?69h\033[2;120s\033[40;2H", "LF, margins, clusters", "\n", ms, limited);
	floodScreen(480, 135, "x", "\033[?69h\033[2;480s\033[135;2H", "LF, margins, 480x135", "\n", ms, limited);
	floodScreen(480, 135, "e\xcc\x81", "\033[?69h\033[2;480s\033[135;2H", "LF, margins, clusters, 480x135", "\n", ms, limited);
	floodScreen(640, 180, "e\xcc\x81", "\033[?69h\033[2;640s\033[180;2H", "LF, margins, clusters, 640x180", "\n", ms, limited);
	floodScreen(512, 256, "x", "\033[?69h\033[2;512s\033[256;2H", "LF, margins, 512x256", "\n", ms, limited);
	floodScreen(512, 256, "x", "\033[?69h\033[2;512s\033[256;2H", "VT and FF, margins, 512x256", "\v\f", ms, limited);
	floodScreen(1300, 100, "x", "\033[4h\033[H", "inserting clusters, 1300x100", "e\xcc\x81\r", ms, limited);
	floodScreen(4, 32767, "x", "\033[?69h\033[2;3s\033[32767;2H", "letters, margins, 4x32767", "abcdefg", ms, limited);
}

int
main(int argc, char **argv)
{
	gvHost host = { .seed = 1 };
	char text[64];

	setvbuf(stdout, NULL, _IOLBF, 0);
	gvEngineInit(&host);
	CHECK(strcmp(gvLibraryVersion(), "1.1.0") == 0);
	CHECK(strcmp(gvErrorString(2, text, sizeof text), "No such file or directory") == 0);
	CHECK(strlen(gvErrorString(99999, text, sizeof text)) > 0);
	testHandles();
	testLimits();
	testNoMemory();
	testFrame();
	testState();
	testDefaultColours();
	testInput();
	testReplyLimit();
	testSlices();
	testSliceSizes();
	testRepeats();
	testFloods(argc > 1 && strcmp(argv[1], "limit") == 0);
	gvReleaseAll();
	printf("enginetest: %ld checks, %ld failures\n", checks, failures);
	return failures != 0;
}
