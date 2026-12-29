/* painttest.c -- tests of the GhosttyPlugin's painter without a VM
 * (run-c-tests.sh, lane paint):
 *
 *   painttest FAMILY CAIRO [limit]
 *
 * first with the stand-in of fakecairo.h, which counts, fails, and lacks
 * functions; then the same pictures, and those that need real glyphs, with the
 * library CAIRO ("": none) and the monospaced font FAMILY.  With "limit" also
 * the times of slow screens, and of their rows: one row may take 25 ms of CPU,
 * and 100 when it has glyphs that cairo has not drawn before (limit.h).
 *
 * The pictures are random: grids with every attribute, clusters as the frames
 * of a terminal have them, and what a terminal showed after random output.  No
 * pixel is compared with a stored one: cairo's versions differ. */

#include <dlfcn.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "gvCairo.h"
#include "fakecairo.h"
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
	printf("painttest.c:%d: ", line);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}

#define CHECK(c) check(c, __LINE__, "%s", #c)
#define CHECKF(c, ...) check(c, __LINE__, __VA_ARGS__)

/* The engine's memory, which can end (run-c-tests.sh renames its functions) */
static long allocationsLeft = -1;

static int
noMemory(void)
{
	return allocationsLeft >= 0 && allocationsLeft-- == 0 ? (allocationsLeft = 0, 1) : 0;
}

void *gvTestMalloc(size_t n);
void *gvTestCalloc(size_t n, size_t m);
void *gvTestRealloc(void *p, size_t n);

void *gvTestMalloc(size_t n) { return noMemory() ? NULL : malloc(n); }
void *gvTestCalloc(size_t n, size_t m) { return noMemory() ? NULL : calloc(n, m); }
void *gvTestRealloc(void *p, size_t n) { return noMemory() ? NULL : realloc(p, n); }

static uint64_t randomState = 11;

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


/*** The host ***/

static void *
load(const char *path, size_t size)
{
	char name[1000];

	if (fakecairo_load(path, size) != NULL) {
		return fakecairo_load(path, size);
	}
	snprintf(name, sizeof name, "%.*s", (int)size, path);
	return dlopen(name, RTLD_NOW | RTLD_LOCAL);
}

static int usesFake;

static void *
find(void *library, const char *name)
{
	return usesFake ? fakecairo_find(library, name) : dlsym(library, name);
}

static int
bind(const char *path)
{
	usesFake = fakecairo_load(path, strlen(path)) != NULL;
	return gvCairoBind(path, strlen(path));
}

static const char *family;
static uint32_t cw, ch, ascent;		/* of the painter made last */

static gvPainter *
painterOf(int64_t handle)
{
	void *p = NULL;

	CHECKF(gvFind(handle, GV_KIND_PAINTER, &p) == 0, "no painter: %ld", (long)handle);
	return p;
}

static int64_t
newPainter(double size)
{
	uint32_t metrics[3] = { 0, 0, 0 };
	const int64_t g = gvPainterNew((const uint8_t *)family, strlen(family), size, metrics);

	CHECKF(g > 0, "a painter answers %ld", (long)g);
	cw = metrics[0];
	ch = metrics[1];
	ascent = metrics[2];
	CHECK(cw >= 1 && ch > ascent && ascent >= 1);
	return g;
}


/*** Pictures ***/

#define MAX_TEXT (4 * GV_MAX_CLUSTER)

typedef struct {
	int columns, rows, width, height;
	uint32_t *grid, *dirty;
	uint8_t **records;		/* of each row, as the image keeps them */
	size_t *sizes;
	uint32_t cursor[4];
	uint8_t *clusters;		/* of the rows painted last: exactly that large */
	size_t clusterBytes;
} Picture;

static uint32_t *
cellAt(const Picture *p, int x, int y)
{
	return p->grid + ((size_t)y * (size_t)p->columns + (size_t)x) * GV_CELL_WORDS;
}

/* Bytes of exactly n, which are not NULL */
static void *
exactly(size_t n)
{
	return calloc(n != 0 ? n : 1, 1);
}

static Picture
newPicture(int columns, int rows, int right, int below_)
{
	Picture p = { .columns = columns, .rows = rows, .width = columns * (int)cw + right, .height = rows * (int)ch + below_ };
	size_t i;

	p.grid = exactly((size_t)columns * (size_t)rows * 16);
	p.dirty = exactly((size_t)rows * 4);
	p.records = exactly((size_t)rows * sizeof *p.records);
	p.sizes = exactly((size_t)rows * sizeof *p.sizes);
	for (i = 0; i < (size_t)columns * (size_t)rows; i++) {
		p.grid[i * 4 + 1] = 0xFFFFFF;
	}
	return p;
}

static void
freePicture(Picture *p)
{
	int y;

	for (y = 0; y < p->rows; y++) {
		free(p->records[y]);
	}
	free(p->records);
	free(p->sizes);
	free(p->grid);
	free(p->dirty);
	free(p->clusters);
}

static int
put(uint32_t c, uint8_t *out)
{
	if (c < 0x80) { out[0] = (uint8_t)c; return 1; }
	if (c < 0x800) { out[0] = (uint8_t)(0xC0 | c >> 6); out[1] = (uint8_t)(0x80 | (c & 63)); return 2; }
	if (c < 0x10000) {
		out[0] = (uint8_t)(0xE0 | c >> 12); out[1] = (uint8_t)(0x80 | (c >> 6 & 63)); out[2] = (uint8_t)(0x80 | (c & 63));
		return 3;
	}
	out[0] = (uint8_t)(0xF0 | c >> 18); out[1] = (uint8_t)(0x80 | (c >> 12 & 63));
	out[2] = (uint8_t)(0x80 | (c >> 6 & 63)); out[3] = (uint8_t)(0x80 | (c & 63));
	return 4;
}

/* The cell shows these code points; cells are set from left to right */
static void
setCell(Picture *p, int x, int y, const uint32_t *text, int n, uint32_t foreground, uint32_t background, uint32_t attributes)
{
	uint32_t *cell = cellAt(p, x, y), head[2];
	uint8_t bytes[MAX_TEXT + 4] = { 0 };
	size_t size = 0, padded;
	int i;

	cell[0] = text[0];
	cell[1] = foreground;
	cell[2] = background;
	cell[3] = attributes;
	if (n < 2) {
		return;
	}
	cell[3] |= GV_ATTR_CLUSTER;
	for (i = 0; i < n; i++) {
		size += (size_t)put(text[i], bytes + size);
	}
	padded = (size + 3) & ~(size_t)3;
	head[0] = (uint32_t)(y * p->columns + x);
	head[1] = (uint32_t)size;
	p->records[y] = realloc(p->records[y], p->sizes[y] + 8 + padded);
	memcpy(p->records[y] + p->sizes[y], head, 8);
	memcpy(p->records[y] + p->sizes[y] + 8, bytes, padded);
	p->sizes[y] += 8 + padded;
}

/* As the image does: count rows of p->dirty, with their clusters */
static int
paint(gvPainter *g, Picture *p, uint32_t *pixels, size_t count)
{
	gvPicture picture = {
		.grid = p->grid, .columns = p->columns, .rows = p->rows, .dirtyRows = p->dirty, .count = count, .cursor = p->cursor
	};
	size_t i;

	free(p->clusters);
	p->clusterBytes = 0;
	/* (each row once, by ascending rows) */
	for (i = 0; i < count; i++) {
		p->clusterBytes += p->sizes[p->dirty[i]];
	}
	p->clusters = exactly(p->clusterBytes);
	p->clusterBytes = 0;
	for (i = 0; i < count; i++) {
		const uint32_t y = p->dirty[i];

		if (p->sizes[y] != 0) {
			memcpy(p->clusters + p->clusterBytes, p->records[y], p->sizes[y]);
			p->clusterBytes += p->sizes[y];
		}
	}
	picture.clusters = p->clusters;
	picture.clusterBytes = p->clusterBytes;
	return gvPainterPaint(g, pixels, p->width, p->height, &picture);
}

static int
paintAll(gvPainter *g, Picture *p, uint32_t *pixels)
{
	int y;

	for (y = 0; y < p->rows; y++) {
		p->dirty[y] = (uint32_t)y;
	}
	return paint(g, p, pixels, (size_t)p->rows);
}

#define PAPER 0x12345678u		/* no pixel of a painter: not opaque */

static uint32_t *
newPixels(const Picture *p)
{
	const size_t n = (size_t)p->width * (size_t)p->height;
	uint32_t *pixels = exactly(n * 4);
	size_t i;

	for (i = 0; i < n; i++) {
		pixels[i] = PAPER;
	}
	return pixels;
}

static int
samePixels(const Picture *p, const uint32_t *a, const uint32_t *b)
{
	return memcmp(a, b, (size_t)p->width * (size_t)p->height * 4) == 0;
}

/* The pixels right of the grid and below it are PAPER, the others opaque */
static int
marginsAreWhole(const Picture *p, const uint32_t *pixels)
{
	int x, y;

	for (y = 0; y < p->height; y++) {
		for (x = 0; x < p->width; x++) {
			const uint32_t v = pixels[(size_t)y * (size_t)p->width + (size_t)x];

			if (x < p->columns * (int)cw && y < p->rows * (int)ch ? v >> 24 != 0xFF : v != PAPER) {
				return 0;
			}
		}
	}
	return 1;
}

/* The same when only the first rows of p->dirty are painted */
static int
rowsAreWhole(const Picture *p, const uint32_t *pixels, size_t count)
{
	int x, y;
	size_t i;

	for (y = 0; y < p->height; y++) {
		for (i = 0; i < count && (y >= p->rows * (int)ch || p->dirty[i] != (uint32_t)y / ch); i++) {
		}
		for (x = 0; x < p->width; x++) {
			const uint32_t v = pixels[(size_t)y * (size_t)p->width + (size_t)x];

			if (i < count && x < p->columns * (int)cw ? v >> 24 != 0xFF : v != PAPER) {
				return 0;
			}
		}
	}
	return 1;
}

/* A letter, a mark, or anything */
static uint32_t
randomCodePoint(void)
{
	switch (below(12)) {
	case 0: return 0x370 + below(0x90);
	case 1: return 0x2500 + below(0xA0);
	case 2: return 0x4E00 + below(5000);
	case 3: return 0x1F300 + below(700);
	case 4: return 0xC0 + below(0x180);
	case 5: return below(2) != 0 ? 0xFDD0 + below(32) : below(17) << 16 | 0xFFFE | below(2);	/* no characters */
	default: return 33 + below(94);
	}
}

static uint32_t
randomMark(void)
{
	static const uint32_t others[] = { 0x200D, 0xFE0F, 0x1F468, 0x1F3FD, 0xE0067, 0x5B0, 0x20E3, 0x93E, 0xE33, 0x1F1EE };

	return below(3) != 0 ? 0x300 + below(0x70) : others[below(10)];
}

static uint32_t
randomColor(void)
{
	static const uint32_t some[] = { 0, 0xFFFFFF, 0xCC0000, 0x1D1F21 };

	return below(3) != 0 ? some[below(4)] : below(0x1000000);
}

static Picture
randomPicture(int columns, int rows)
{
	Picture p = newPicture(columns, rows, (int)below(20), (int)below(20));
	uint32_t foreground = 0xFFFFFF, background = 0, attributes = 0, text[GV_MAX_CLUSTER];
	int x, y, i, n;

	for (y = 0; y < rows; y++) {
		for (x = 0; x < columns; x++) {
			if (below(4) == 0) {
				foreground = randomColor();
				background = randomColor();
				attributes = below(3) == 0 ? 0 : below(1 << 11) | below(2) << 19;
			}
			n = below(10) == 0 ? 2 + (int)below(GV_MAX_CLUSTER - 1) : 1;
			text[0] = below(8) == 0 && n == 1 ? 0 : below(8) == 0 ? 32 : randomCodePoint();
			for (i = 1; i < n; i++) {
				text[i] = randomMark();
			}
			if (text[0] >= 0x3000 && x + 1 < columns) {
				setCell(&p, x, y, text, n, foreground, background, attributes | GV_WIDE << GV_ATTR_WIDE_SHIFT);
				text[0] = 0;
				setCell(&p, ++x, y, text, 1, foreground, background, attributes | 2u << GV_ATTR_WIDE_SHIFT);
			} else {
				setCell(&p, x, y, text, n, foreground, background, attributes);
			}
		}
	}
	p.cursor[0] = below((uint32_t)columns);
	p.cursor[1] = below((uint32_t)rows);
	p.cursor[2] = below(5);
	p.cursor[3] = randomColor();
	return p;
}


/*** With any cairo ***/

/* Painting some rows gives what painting all gives, in any order, twice, over
 * anything, in one call or in several */
static void
testRows(int rounds)
{
	static const double sizes[] = { 14, 9, 12.5, 1, 30 };
	int round;

	for (round = 0; round < rounds; round++) {
		const int64_t g = newPainter(sizes[round % 5]);
		Picture p = randomPicture(1 + (int)below(60), 1 + (int)below(12)), other;
		uint32_t *all = newPixels(&p), *some = newPixels(&p), *before = exactly((size_t)p.width * (size_t)p.height * 4);
		int y, n, k;

		CHECK(paintAll(painterOf(g), &p, all) == 0);
		CHECK(marginsAreWhole(&p, all));
		/* another picture first, so that every row has something to cover */
		other = randomPicture(p.columns, p.rows);
		other.width = p.width;
		other.height = p.height;
		CHECK(paintAll(painterOf(g), &other, some) == 0);
		memcpy(before, some, (size_t)p.width * (size_t)p.height * 4);
		for (n = 0, y = 0; y < p.rows; y++) {
			if (below(2) != 0) {
				p.dirty[n++] = (uint32_t)y;
			}
		}
		CHECK(paint(painterOf(g), &p, some, (size_t)n) == 0);
		for (y = 0, k = 0; y < p.rows; y++) {
			const int painted = k < n && p.dirty[k] == (uint32_t)y;
			const size_t from = (size_t)y * ch * (size_t)p.width, size = ch * (size_t)p.width * 4;

			CHECKF(memcmp(some + from, (painted ? all : before) + from, size) == 0,
				"round %d, row %d of %d, painted: %d", round, y, p.rows, painted);
			k += painted;
		}
		/* the others, one call for each, the last one first */
		for (y = p.rows - 1; y >= 0; y--) {
			p.dirty[0] = (uint32_t)y;
			CHECK(paint(painterOf(g), &p, some, 1) == 0);
		}
		CHECKF(samePixels(&p, all, some), "round %d: row by row differs", round);
		CHECK(gvRelease(g) == 0);
		free(all);
		free(some);
		free(before);
		freePicture(&p);
		freePicture(&other);
	}
}

/* Any order of the rows, clusters of rows that are not painted, none for
 * cells that say they have one, and a last record without its padding */
static void
testClusters(void)
{
	const int64_t g = newPainter(14);
	const uint32_t accent[] = { 'e', 0x302 }, letter[] = { 'x', 0x328 };	/* (their dots are not all on those of the letter) */
	Picture p = newPicture(5, 3, 0, 0);
	uint32_t *all = newPixels(&p), *some = newPixels(&p), rows[] = { 2, 0, 1, 0 };
	gvPicture picture;

	setCell(&p, 1, 0, accent, 2, 0xFFFFFF, 0, 0);
	setCell(&p, 4, 0, letter, 2, 0xFFFF00, 0, 1);
	setCell(&p, 0, 2, accent, 2, 0xFFFFFF, 0, 0);
	setCell(&p, 4, 2, accent, 2, 0xFF00FF, 0, 2);
	CHECK(paintAll(painterOf(g), &p, all) == 0);
	CHECK(p.clusterBytes == 4 * 12);
	picture = (gvPicture){ .grid = p.grid, .columns = 5, .rows = 3, .dirtyRows = rows, .count = 4, .cursor = p.cursor,
		.clusters = p.clusters, .clusterBytes = p.clusterBytes };
	CHECK(gvPainterPaint(painterOf(g), some, p.width, p.height, &picture) == 0);
	CHECK(samePixels(&p, all, some));
	picture.clusterBytes--;		/* e and U+0302 are 3 bytes: the frame has no room for the padding */
	CHECK(gvPainterPaint(painterOf(g), some, p.width, p.height, &picture) == 0);
	CHECK(samePixels(&p, all, some));
	picture.clusterBytes = 0;
	picture.clusters = NULL;
	CHECK(gvPainterPaint(painterOf(g), some, p.width, p.height, &picture) == 0);
	CHECK(!samePixels(&p, all, some));
	cellAt(&p, 1, 0)[3] &= ~GV_ATTR_CLUSTER;
	cellAt(&p, 4, 0)[3] &= ~GV_ATTR_CLUSTER;
	cellAt(&p, 0, 2)[3] &= ~GV_ATTR_CLUSTER;
	cellAt(&p, 4, 2)[3] &= ~GV_ATTR_CLUSTER;
	CHECK(gvPainterPaint(painterOf(g), all, p.width, p.height, &picture) == 0);
	CHECK(samePixels(&p, all, some));
	CHECK(gvRelease(g) == 0);
	free(all);
	free(some);
	freePicture(&p);
}

/* What is refused, with no pixel written */
static void
testRefusals(void)
{
	static const struct {
		const char *what, *bytes;
		size_t size;
	} records[] = {
#define RECORD(what, s) { what, s, sizeof s - 1 }
		RECORD("no size", "\1\0\0\0"),
		RECORD("a size cut", "\1\0\0\0\3\0\0"),
		RECORD("no text", "\1\0\0\0\3\0\0\0"),
		RECORD("a text cut", "\1\0\0\0\3\0\0\0e\314"),
		RECORD("the largest size", "\1\0\0\0\377\377\377\377e\314\201\0"),
		RECORD("an empty text", "\1\0\0\0\0\0\0\0"),
		RECORD("one code point", "\1\0\0\0\1\0\0\0e\0\0\0"),
		RECORD("a cell outside", "\17\0\0\0\3\0\0\0e\314\201\0"),
		RECORD("the largest cell", "\377\377\377\377\3\0\0\0e\314\201\0"),
		RECORD("a cell twice", "\1\0\0\0\3\0\0\0e\314\201\0\1\0\0\0\3\0\0\0e\314\201\0"),
		RECORD("cells backwards", "\2\0\0\0\3\0\0\0e\314\201\0\1\0\0\0\3\0\0\0e\314\201\0"),
		RECORD("bytes after the last", "\1\0\0\0\3\0\0\0e\314\201\0\2"),
		RECORD("half a character", "\1\0\0\0\2\0\0\0e\314\0\0"),
		RECORD("a second half", "\1\0\0\0\2\0\0\0e\201\0\0"),
		RECORD("an overlong form", "\1\0\0\0\3\0\0\0e\300\200\0"),
		RECORD("a longer one", "\1\0\0\0\4\0\0\0e\340\200\200"),
		RECORD("a surrogate", "\1\0\0\0\4\0\0\0e\355\240\200"),
		RECORD("beyond Unicode", "\1\0\0\0\5\0\0\0e\364\220\200\200\0\0\0"),
		RECORD("a wrong byte", "\1\0\0\0\2\0\0\0e\377\0\0"),
		RECORD("a zero", "\1\0\0\0\2\0\0\0e\0\0\0"),
		RECORD("eighteen", "\1\0\0\0\22\0\0\0eeeeeeeeeeeeeeeeee\0\0"),
	};
	static const uint8_t seventeen[] = "\1\0\0\0\21\0\0\0eeeeeeeeeeeeeeeee\0\0";
	const int64_t g = newPainter(14);
	gvPainter *painter = painterOf(g);
	Picture p = newPicture(5, 3, 2, 2);
	uint32_t *pixels = newPixels(&p), *paper = newPixels(&p);
	gvPicture picture = { .grid = p.grid, .columns = 5, .rows = 3, .dirtyRows = p.dirty, .count = 3, .cursor = p.cursor };
	size_t i;

#define REFUSED(code) do { \
		CHECK(gvPainterPaint(painter, pixels, p.width, p.height, &picture) == code); \
		CHECK(samePixels(&p, pixels, paper)); \
	} while (0)
	for (i = 0; i < sizeof records / sizeof records[0]; i++) {
		uint8_t *copy = exactly(records[i].size);

		memcpy(copy, records[i].bytes, records[i].size);
		picture.clusters = copy;
		picture.clusterBytes = records[i].size;
		CHECKF(gvPainterPaint(painter, pixels, p.width, p.height, &picture) == GV_E_INDEX, "a record with %s is taken", records[i].what);
		CHECKF(samePixels(&p, pixels, paper), "a record with %s: something is painted", records[i].what);
		free(copy);
	}
	picture.clusterBytes = 0;
	p.dirty[2] = 3;
	REFUSED(GV_E_INDEX);
	p.dirty[2] = UINT32_MAX;
	REFUSED(GV_E_INDEX);
	p.dirty[2] = 0;
	p.cursor[2] = GV_CURSOR_HOLLOW + 1;
	REFUSED(GV_E_ARGUMENT);
	p.cursor[2] = GV_CURSOR_BAR;
	p.cursor[0] = 5;
	REFUSED(GV_E_INDEX);
	p.cursor[0] = 0;
	p.cursor[1] = 3;
	REFUSED(GV_E_INDEX);
	p.cursor[2] = GV_CURSOR_NONE;		/* then its place does not matter */
	CHECK(gvPainterPaint(painter, paper, 5 * (int)cw - 1, p.height, &picture) == GV_E_ARGUMENT);
	CHECK(gvPainterPaint(painter, paper, p.width, 3 * (int)ch - 1, &picture) == GV_E_ARGUMENT);
	picture.columns = picture.rows = 65535;
	REFUSED(GV_E_ARGUMENT);
	picture.columns = 5;
	picture.rows = 3;
	/* the memory for the clusters */
	picture.clusters = seventeen;
	picture.clusterBytes = sizeof seventeen - 1;
	allocationsLeft = 0;
	REFUSED(GV_E_NOMEM);
	allocationsLeft = -1;
	CHECK(gvPainterPaint(painter, pixels, p.width, p.height, &picture) == 0);
	picture.count = 0;
	CHECK(gvPainterPaint(painter, pixels, p.width, p.height, &picture) == 0);

	free(pixels);
	free(paper);
	freePicture(&p);

	/* wider than cairo can: its answer, CAIRO_STATUS_INVALID_SIZE */
	p = newPicture(32767 / (int)cw + 1, 1, 0, 0);
	pixels = newPixels(&p);
	paper = newPixels(&p);
	picture = (gvPicture){ .grid = p.grid, .columns = p.columns, .rows = 1, .dirtyRows = p.dirty, .count = 1, .cursor = p.cursor };
	REFUSED(-32);
	picture.columns--;
	CHECK(gvPainterPaint(painter, pixels, p.width, p.height, &picture) == 0);
	CHECK(pixels[0] == 0xFF000000 && pixels[p.width - 1] == PAPER);
	CHECK(gvRelease(g) == 0);
	free(pixels);
	free(paper);
	freePicture(&p);
}

/* Random bytes as records, any word in the grid, any rows, pixels of any size:
 * refused, or painted without harm */
static void
testHostile(int rounds)
{
	const int64_t g = newPainter(14);
	int round, taken = 0;

	for (round = 0; round < rounds; round++) {
		Picture p = randomPicture(1 + (int)below(20), 1 + (int)below(4));
		uint32_t *pixels, *paper;
		gvPicture picture = { .grid = p.grid, .columns = p.columns, .rows = p.rows, .dirtyRows = p.dirty, .cursor = p.cursor };
		int code, k;

		pixels = newPixels(&p);
		CHECK(paintAll(painterOf(g), &p, pixels) == 0);		/* (which joins the records) */
		free(pixels);
		if (below(6) == 0) {
			p.width = 1 + (int)below((uint32_t)p.width + 20);
			p.height = 1 + (int)below((uint32_t)p.height + 20);
		}
		pixels = newPixels(&p);
		paper = newPixels(&p);
		if (below(4) == 0) {
			p.dirty[below((uint32_t)p.rows)] = below((uint32_t)p.rows + 1);
			p.dirty[below((uint32_t)p.rows)] = below(50) == 0 ? UINT32_MAX : 0;
		}
		for (k = (int)below(4); k > 0 && p.clusterBytes != 0; k--) {
			const size_t at = below((uint32_t)p.clusterBytes);

			p.clusters[at] = below(2) != 0 ? (uint8_t)below(256) : (uint8_t)(p.clusters[at] ^ 1 << below(8));
		}
		for (k = (int)below(4); k > 0; k--) {
			const uint32_t at = below((uint32_t)(p.columns * p.rows * 4));

			p.grid[at] = below(2) != 0 ? below(0x7FFFFFFF) * 2 + below(2) : 0xD700 + below(0x300);
		}
		if (below(5) == 0) {
			p.cursor[below(4)] = below(6);
		}
		picture.clusterBytes = below(3) == 0 ? below((uint32_t)p.clusterBytes + 1) : p.clusterBytes;
		picture.clusters = exactly(picture.clusterBytes);
		memcpy((uint8_t *)picture.clusters, p.clusters, picture.clusterBytes);
		picture.count = below((uint32_t)p.rows + 1);
		code = gvPainterPaint(painterOf(g), pixels, p.width, p.height, &picture);
		CHECKF(code == 0 || ((code == GV_E_INDEX || code == GV_E_ARGUMENT) && samePixels(&p, pixels, paper)), "round %d: %d", round, code);
		taken += code == 0;
		CHECK(code != 0 || rowsAreWhole(&p, pixels, picture.count));
		free((uint8_t *)picture.clusters);
		free(pixels);
		free(paper);
		freePicture(&p);
	}
	CHECKF(taken > rounds / 5 && taken < rounds * 4 / 5, "%d of %d taken", taken, rounds);
	CHECK(gvRelease(g) == 0);
}

static uint32_t
pixel(const Picture *p, const uint32_t *pixels, int x, int y)
{
	return pixels[(size_t)y * (size_t)p->width + (size_t)x];
}

/* The pixels of a rectangle that are not 0xFF000000 | color */
static int
others(const Picture *p, const uint32_t *pixels, int x, int y, int width, int height, uint32_t color)
{
	int i, k, n = 0;

	for (k = y; k < y + height; k++) {
		for (i = x; i < x + width; i++) {
			n += pixel(p, pixels, i, k) != (0xFF000000 | color);
		}
	}
	return n;
}

/* Backgrounds, lines and cursors, pixel by pixel */
static void
testPlaces(void)
{
	const int64_t g = newPainter(14);
	const int w = (int)cw, h = (int)ch;
	const uint32_t blank = 0, a = 'a';
	Picture p = newPicture(6, 2, 3, 3);
	uint32_t *pixels = newPixels(&p);
	int x, y;

	for (y = 0; y < 2; y++) {
		for (x = 0; x < 6; x++) {
			setCell(&p, x, y, &blank, 1, 0xFF0000, (uint32_t)(y * 6 + x) * 0x010203, 0);
		}
	}
#define PAINT CHECK(paintAll(painterOf(g), &p, pixels) == 0)
#define AT(x, y) (x) * w, (y) * h
	PAINT;
	for (y = 0; y < 2; y++) {
		for (x = 0; x < 6; x++) {
			CHECK(others(&p, pixels, AT(x, y), w, h, (uint32_t)(y * 6 + x) * 0x010203) == 0);
		}
	}
	CHECK(marginsAreWhole(&p, pixels));
	for (y = 0; y < 2; y++) {
		for (x = 0; x < 6; x++) {
			cellAt(&p, x, y)[2] = 0;
		}
	}
	/* the lines of blank cells: the underlines are all the same, for now */
	for (x = 0; x < 6; x++) {
		cellAt(&p, x, 1)[3] = (uint32_t[]){ 1 << 8, 5 << 8, GV_ATTR_STRIKE, GV_ATTR_OVERLINE, 0x7C0, 0 }[x];
	}
	PAINT;
	CHECK(others(&p, pixels, 0, 0, 6 * w, h, 0) == 0);
	CHECK(others(&p, pixels, 0, h + (int)ascent + 1, 2 * w, 1, 0xFF0000) == 0);
	CHECK(others(&p, pixels, 2 * w, h + (int)ascent * 2 / 3, w, 1, 0xFF0000) == 0);
	CHECK(others(&p, pixels, 3 * w, h, w, 1, 0xFF0000) == 0);
	CHECK(others(&p, pixels, AT(0, 1), 6 * w, h, 0) == 7 * w);
	CHECK(others(&p, pixels, AT(5, 1), w, h, 0) == 0);

	/* the cursors, over an empty cell, and a wide one at the edge */
	p.cursor[0] = 1;
	p.cursor[3] = 0x00FF00;
	for (p.cursor[2] = 1; p.cursor[2] <= 4; p.cursor[2]++) {
		const int n = (int[]){ 0, 2 * h, w * h, 2 * w, 2 * w + 2 * h - 4 }[p.cursor[2]];
		const int wide = (int[]){ 0, 2 * h, 2 * w * h, 4 * w, 4 * w + 2 * h - 4 }[p.cursor[2]];

		PAINT;
		CHECKF(others(&p, pixels, AT(1, 0), w, h, 0) == n && others(&p, pixels, 0, 0, 6 * w, h, 0) == n, "cursor %u", p.cursor[2]);
		cellAt(&p, 1, 0)[3] = GV_WIDE << GV_ATTR_WIDE_SHIFT;
		PAINT;
		CHECKF(others(&p, pixels, AT(1, 0), 2 * w, h, 0) == wide, "cursor %u, wide", p.cursor[2]);
		cellAt(&p, 1, 0)[3] = 0;
	}
	p.cursor[0] = 5;
	p.cursor[2] = GV_CURSOR_BLOCK;
	cellAt(&p, 5, 0)[3] = GV_WIDE << GV_ATTR_WIDE_SHIFT;
	PAINT;
	CHECK(others(&p, pixels, AT(5, 0), w, h, 0x00FF00) == 0 && marginsAreWhole(&p, pixels));
	/* a block shows its letter in the colour behind it */
	setCell(&p, 5, 0, &a, 1, 0xFFFFFF, 0, 0);
	p.cursor[3] = 0xFFFFFF;
	PAINT;
	x = others(&p, pixels, AT(5, 0), w, h, 0xFFFFFF);
	CHECK(x > 0 && x < w * h);
	p.cursor[2] = GV_CURSOR_NONE;
	PAINT;
	CHECK(others(&p, pixels, AT(5, 0), w, h, 0) == x);
	CHECK(gvRelease(g) == 0);
	free(pixels);
	freePicture(&p);
}

/* A letter looks the same in every cell */
static void
testSameLetter(void)
{
	const int64_t g = newPainter(14);
	const uint32_t text[] = { 'g', 'g', 0x3B1, 0x3B1, 0x20AC, 0x20AC };
	Picture p = newPicture(24, 2, 0, 0);
	uint32_t *pixels = newPixels(&p);
	int i, x, y;

	for (i = 0; i < 6; i++) {
		setCell(&p, 4 * i + 1, i % 2, &text[i], 1, 0xE0E0E0, 0x202020, (uint32_t)i / 2);
	}
	CHECK(paintAll(painterOf(g), &p, pixels) == 0);
	for (i = 0; i < 3; i++) {
		int same = 1, ink = 0;

		for (y = 0; y < (int)ch; y++) {
			for (x = -(int)cw; x < 2 * (int)cw; x++) {
				const uint32_t one = pixel(&p, pixels, (8 * i + 1) * (int)cw + x, y);

				same &= one == pixel(&p, pixels, (8 * i + 5) * (int)cw + x, (int)ch + y);
				ink += one != 0xFF202020;
			}
		}
		CHECKF(same && ink > 0, "letter %d", i);
	}
	CHECK(gvRelease(g) == 0);
	free(pixels);
	freePicture(&p);
}

/* A program can print code points that are no characters.  They look like
 * U+FFFD, and the font still has its glyphs after them. */
static void
testNoCharacters(void)
{
	const int64_t g = newPainter(14);
	const uint32_t replacement = 0xFFFD, others[] = { 0xD800, 0xDFFF, 0x110000, 0xFFFFFFFE, 0xFFFFFFFF };
	Picture p = newPicture(3, 1, 0, 0);
	uint32_t *pixels = newPixels(&p), *expected = newPixels(&p);
	uint32_t i, c;

	setCell(&p, 0, 0, &replacement, 1, 0xFFFFFF, 0, 0);
	c = 'x';
	setCell(&p, 2, 0, &c, 1, 0xFFFFFF, 0, 0);
	CHECK(paintAll(painterOf(g), &p, expected) == 0);
	for (i = 0; i < 32 + 34 + 5; i++) {
		c = i < 32 ? 0xFDD0 + i : i < 66 ? (i - 32) / 2 << 16 | 0xFFFE | (i & 1) : others[i - 66];
		setCell(&p, 0, 0, &c, 1, 0xFFFFFF, 0, 0);
		CHECKF(paintAll(painterOf(g), &p, pixels) == 0 && samePixels(&p, pixels, expected), "U+%04X", c);
	}
	/* a letter not seen before */
	c = 'y';
	setCell(&p, 0, 0, &c, 1, 0xFFFFFF, 0, 0);
	CHECK(paintAll(painterOf(g), &p, pixels) == 0 && !samePixels(&p, pixels, expected));
	CHECK(gvRelease(g) == 0);
	free(pixels);
	free(expected);
	freePicture(&p);
}

/* What a terminal shows after random output: its records are taken, and the
 * rows that changed are enough */
static void
testTerminal(int rounds)
{
	static const char *const pieces[] = {
		"e\xCC\x81", "a\xCC\x88\xCC\x81\xCC\xA3", "\xE4\xB8\xAD", "\xF0\x9F\x98\x80", "\xE2\x94\x80\xE2\x94\xBC", "\xCE\xB1\xCE\xB2",
		"\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7", "\xE2\x9D\xA4\xEF\xB8\x8F", "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD",
		"\xEF\xBF\xBF", "\xEF\xB7\x90", "\xF0\x9F\xBF\xBE", "\xF0\x9F\x87\xAE\xF0\x9F\x87\xB9",
		"\xE0\xA4\x95\xE0\xA4\xBE", "\xE0\xB8\x99\xE0\xB9\x89\xE0\xB8\xB3",
		"\r\n", "\033[1m", "\033[3m", "\033[4m", "\033[9;53m", "\033[7m", "\033[2m", "\033[m", "\033[31;44m", "\033[38;5;200m", "\033[K", "\033[L",
		"\033[H", "\033[?2027h", "\033[?2027l", "\033[S", "\033[?7l", "\033[?7h", "\t", "hello world", "x", " ", "\033[2 q", "\033[4 q", "\033[6 q", "\033[?25l", "\033[?25h"
	};
	const int64_t g = newPainter(14);
	int round, k, i;

	for (round = 0; round < rounds; round++) {
		const int columns = 2 + (int)below(40), rows = 1 + (int)below(10);
		const int64_t handle = gvTermNew(columns, rows, cw, ch, 10000);
		const size_t room = (size_t)(columns * rows) * (8 + MAX_TEXT);
		Picture p = newPicture(columns, rows, 0, 0);
		uint32_t *pixels = newPixels(&p), *all = newPixels(&p), *header = exactly(128), *dirty = exactly((size_t)rows * 4);
		uint8_t *clusters = exactly(room);
		int before = -1, taken = 1;
		void *t = NULL;

		CHECK(gvFind(handle, GV_KIND_TERMINAL, &t) == 0);
		for (k = 0; k < 12; k++) {
			char text[600] = "";
			int changed, n = 0, at;
			size_t r, size;

			for (i = 0; i < 30; i++) {
				strcat(text, pieces[below(sizeof pieces / sizeof pieces[0])]);
				if (below(20) == 0) {
					strcat(text, "e");
					for (at = (int)below(20); at > 0 && strlen(text) < 500; at--) {
						strcat(text, "\xCC\x81");
					}
				}
				if (strlen(text) > 500) {
					break;
				}
			}
			while (gvFeed(t, (const uint8_t *)text, strlen(text), INT64_MAX) == 0) {
			}
			/* now and then without room for all */
			size = below(8) == 0 ? below((uint32_t)room) : room;
			changed = gvTermFrame(t, header, p.grid, (size_t)(columns * rows * 4), dirty, (size_t)rows, clusters, size);
			CHECK(changed >= 0);
			for (i = 0; i < changed; i++) {
				p.sizes[dirty[i]] = 0;
			}
			for (r = 0; r + 8 < header[GV_H_CLUSTER_BYTES]; ) {
				uint32_t record[2], y;
				size_t next;

				memcpy(record, clusters + r, 8);
				y = record[0] / (uint32_t)columns;
				next = r + 8 + ((record[1] + 3) & ~3u);
				if (next > header[GV_H_CLUSTER_BYTES]) {
					memset(clusters + header[GV_H_CLUSTER_BYTES], 0, next - header[GV_H_CLUSTER_BYTES]);
				}
				p.records[y] = realloc(p.records[y], p.sizes[y] + next - r);
				memcpy(p.records[y] + p.sizes[y], clusters + r, next - r);
				p.sizes[y] += next - r;
				r = next;
			}
			p.cursor[0] = header[GV_H_CURSOR_X];
			p.cursor[1] = header[GV_H_CURSOR_Y];
			p.cursor[2] = header[GV_H_CURSOR_VISIBLE] == 0 ? GV_CURSOR_NONE : header[GV_H_CURSOR_STYLE] + 1;
			p.cursor[3] = 0xC0C0C0;
			/* the rows that changed, and those of the cursor */
			for (i = 0, at = 0; i < rows; i++) {
				const int isDirty = at < changed && dirty[at] == (uint32_t)i;

				at += isDirty;
				if (isDirty || i == before || (p.cursor[2] != 0 && p.cursor[1] == (uint32_t)i)) {
					p.dirty[n++] = (uint32_t)i;
				}
			}
			before = p.cursor[2] != 0 ? (int)p.cursor[1] : -1;
			taken &= paint(painterOf(g), &p, pixels, (size_t)n) == 0;
			taken &= paintAll(painterOf(g), &p, all) == 0;
			CHECKF(taken, "round %d: refused", round);
			CHECKF(samePixels(&p, pixels, all), "round %d, frame %d: the changed rows are not enough", round, k);
			/* the frame's own bytes, whole */
			if (changed > 0) {
				gvPicture picture = { .grid = p.grid, .columns = columns, .rows = rows, .dirtyRows = dirty, .count = (size_t)changed,
					.cursor = p.cursor, .clusters = clusters, .clusterBytes = header[GV_H_CLUSTER_BYTES] };

				CHECK(gvPainterPaint(painterOf(g), pixels, p.width, p.height, &picture) == 0);
				CHECK(samePixels(&p, pixels, all));
			}
		}
		CHECK(gvRelease(handle) == 0);
		free(pixels);
		free(all);
		free(header);
		free(dirty);
		free(clusters);
		freePicture(&p);
	}
	CHECK(gvRelease(g) == 0);
}

static void
testPainters(void)
{
	static const char *const names[] = { "", "a\xFF", "\xC3", "\xED\xA0\x80" };
	int64_t g[GV_MAX_PAINTERS], other;
	uint32_t metrics[3] = { 7, 7, 7 };
	size_t i;

#define NEW(name, n, size) gvPainterNew((const uint8_t *)name, n, size, metrics)
	for (i = 0; i < 4; i++) {
		CHECK(NEW(names[i], strlen(names[i]), 14) == GV_E_ARGUMENT);
	}
	CHECK(NEW("a\0b", 3, 14) == GV_E_ARGUMENT);
	CHECK(NEW("a", 1, 0.99) == GV_E_ARGUMENT);
	CHECK(NEW("a", 1, 1000.1) == GV_E_ARGUMENT);
	CHECK(NEW("a", 1, NAN) == GV_E_ARGUMENT);
	CHECK(NEW("a", 1, INFINITY) == GV_E_ARGUMENT);
	CHECK(metrics[0] == 7 && metrics[1] == 7 && metrics[2] == 7);
	for (i = 0; i < GV_MAX_PAINTERS; i++) {
		g[i] = newPainter(10 + (double)(i % 3));
	}
	CHECK(gvLive(GV_KIND_PAINTER) == GV_MAX_PAINTERS);
	CHECK(NEW("a", 1, 14) == GV_E_LIMIT);
	CHECK(gvRelease(g[5]) == 0 && gvRelease(g[5]) == GV_E_NOTFOUND);
	other = newPainter(1000);
	CHECK(cw > 100 || usesFake);
	CHECK(gvRelease(other) == 0);
	CHECK(gvReleaseAll() == GV_MAX_PAINTERS - 1);
	CHECK(gvLive(GV_KIND_PAINTER) == 0);
	for (i = 0; i < 3; i++) {	/* the table of the handles, the painter, the name */
		allocationsLeft = (long)i;
		CHECK(NEW("a", 1, 14) == GV_E_NOMEM);
		allocationsLeft = -1;
		CHECK(gvReleaseAll() == 0);
	}
}


/*** With the stand-in: what fails, and what is left ***/

static void
testBinding(void)
{
	static const char *const functions[] = {
#define NAME(type, name, parameters) "cairo_" #name,
		GV_CAIRO_FUNCTIONS(NAME)
	};

	uint32_t metrics[3];
	char name[80];
	size_t i;

	CHECK(NEW("a", 1, 14) == GV_E_UNSUPPORTED);
	CHECK(bind("/no/such/libcairo.so.2") == GV_E_NOTFOUND);
	CHECK(bind("old") == GV_E_UNSUPPORTED);
	for (i = 0; i < sizeof functions / sizeof functions[0]; i++) {
		snprintf(name, sizeof name, "without %s", functions[i]);
		CHECKF(bind(name) == GV_E_NOTFOUND, "%s", name);
	}
	CHECK(NEW("a", 1, 14) == GV_E_UNSUPPORTED);
	CHECK(bind("fake") == FAKECAIRO_VERSION);
	CHECK(gvRelease(newPainter(14)) == 0);
	/* a failure leaves what is bound */
	CHECK(bind("old") == GV_E_UNSUPPORTED && bind("without cairo_show_glyphs") == GV_E_NOTFOUND);
	CHECK(gvRelease(newPainter(14)) == 0);
}

/* Each call of cairo that can fail does so once: an answer, and nothing left */
static void
testFailures(void)
{
	const int64_t g = newPainter(14);
	Picture p = randomPicture(30, 3);
	uint32_t *pixels = newPixels(&p), metrics[3];
	const long objects = fakecairo_objects(), fonts = fakecairo_fonts();
	long i, failed = 0;

	CHECK(objects == fonts && fonts == 4);
	for (i = 0; i < 6; i++) {
		int64_t other;

		fakecairo_fail(i, 7);
		other = NEW("a", 1, 14);
		fakecairo_fail(-1, 0);
		/* (the first is the surface that only gives the options) */
		CHECKF(i == 0 ? other > 0 : other == -7, "failure %ld: %ld", i, (long)other);
		if (other > 0) {
			CHECK(gvRelease(other) == 0);
		}
		CHECK(fakecairo_objects() == objects);
		fakecairo_fail(i, 1);
		other = NEW("a", 1, 14);
		fakecairo_fail(-1, 0);
		CHECK(i == 0 ? gvRelease(other) == 0 : other == GV_E_NOMEM);
		CHECK(fakecairo_objects() == objects && gvLive(GV_KIND_PAINTER) == 1);
	}
	for (i = 0; i < 2000; i++) {
		const int64_t one = newPainter(14);
		int code;

		fakecairo_fail(i, 11);
		code = paintAll(painterOf(one), &p, pixels);
		fakecairo_fail(-1, 0);
		CHECKF(code == 0 || code == -11, "failure %ld: %d", i, code);
		failed += code != 0;
		CHECK(gvRelease(one) == 0);
		CHECK(fakecairo_objects() == objects);
		if (code == 0) {
			break;
		}
	}
	CHECKF(failed > 20 && i < 2000, "%ld calls failed", failed);
	CHECK(paintAll(painterOf(g), &p, pixels) == 0);
	CHECK(gvReleaseAll() == 1);
	CHECK(fakecairo_objects() == 0);
	free(pixels);
	freePicture(&p);
}

/* Where the glyphs of a cluster go, in fonts of every kind.  A letter of the
 * stand-in has an advance of 7.5 in a cell of 8 pixels; its marks: fakecairo.c */
static void
testClusterPlaces(void)
{
	static const struct {
		uint32_t text[6];
		int isWide, count, places[6];
	} all[] = {
		{ { 'e', 0x301 }, 0, 2, { 0, 8 } },		/* ink left of the origin: its middle over that of the letter */
		{ { 'e', 0x323 }, 0, 2, { 0, 4 } },		/* around the origin */
		{ { 'e', 0x331 }, 0, 2, { 0, 0 } },		/* in a cell of its own */
		{ { 'e', 0x323, 0x301, 0x331 }, 0, 4, { 0, 4, 8, 0 } },
		{ { ' ', 0x301 }, 0, 1, { 8 } },
		{ { 'o', 0x31B, 0x301 }, 0, 3, { 0, 6, 8 } },	/* the horn ends where the letter does */
		{ { 't', 0x361 }, 0, 2, { 0, 4 } },		/* a tie: its middle where the letter ends */
		{ { 0xE01, 0xE34 }, 0, 2, { 0, 8 } },		/* a vowel of Thai: after the letter */
		{ { 'e', 0x200D, 0xFE0F, 0xE0067 }, 0, 1, { 0 } },
		{ { 0x915, 0x93E }, 1, 2, { 0, 8 } },		/* a vowel sign of Devanagari has a place of its own */
		{ { 0x928, 0x94D, 0x926, 0x940 }, 1, 4, { 0, 0, 4, 9 } },	/* 22.5 pixels in 16 */
		{ { 0xE19, 0xE34, 0xE33, 0x301 }, 1, 4, { 0, 8, 8, 15 } },	/* each mark over the letter before it */
		{ { 0x1F1EE, 0x1F1F9 }, 1, 2, { 0, 8 } },	/* a flag, as two letters */
		{ { 0x1F1EE, 0x1F1F9 }, 0, 2, { 0, 1 } },
		{ { 0x1F44D, 0x1F3FD }, 1, 2, { 0, 0 } },	/* the parts of an emoji */
		{ { 0x1F468, 0x200D, 0x1F469, 0x200D, 0x1F467 }, 1, 3, { 0, 0, 0 } },
		{ { 'e', 0x465, 0x301 }, 1, 3, { 0, 8, 15 } },	/* two with the same place in the painter's table */
	};
	const int64_t g = newPainter(14);
	size_t i;

	CHECK(cw == 8);
	for (i = 0; i < sizeof all / sizeof all[0]; i++) {
		Picture p = newPicture(4, 1, 0, 0);
		uint32_t *pixels = newPixels(&p);
		gvGlyph glyphs[6];
		int n = 0, k;

		while (n < 6 && all[i].text[n] != 0) {
			n++;
		}
		setCell(&p, 1, 0, all[i].text, n, 0xFFFFFF, 0, all[i].isWide ? GV_WIDE << GV_ATTR_WIDE_SHIFT : 0);
		CHECK(paintAll(painterOf(g), &p, pixels) == 0);
		n = fakecairo_shown(glyphs, 6);
		CHECKF(n == all[i].count, "cluster %zu: %d glyphs", i, n);
		for (k = 0; k < n && k < all[i].count; k++) {
			CHECKF(glyphs[k].x == 8 + all[i].places[k], "cluster %zu: glyph %d is at %g, not at %d", i, k, glyphs[k].x - 8, all[i].places[k]);
		}
		free(pixels);
		freePicture(&p);
	}
	CHECK(gvRelease(g) == 0);
}


/*** With real glyphs ***/

static long
residentKB(void)
{
	long pages = 0, resident = 0;
	FILE *f = fopen("/proc/self/statm", "r");

	if (f != NULL) {
		if (fscanf(f, "%ld %ld", &pages, &resident) != 2) {
			resident = 0;
		}
		fclose(f);
	}
	return resident * (sysconf(_SC_PAGESIZE) / 1024);
}

#ifndef __has_feature
# define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || __has_feature(address_sanitizer)
# define KEEPS_FREED_MEMORY 1		/* and looks for leaks itself, at the end */
#else
# define KEEPS_FREED_MEMORY 0
#endif

/* A thousand painters, each used, leave nothing */
static void
testManyPainters(int count)
{
	uint32_t *pixels;
	long first = 0, last;
	Picture p;
	int i;

	CHECK(gvRelease(newPainter(14)) == 0);
	p = randomPicture(20, 2);
	pixels = newPixels(&p);
	for (i = 0; i < 2 * count; i++) {
		const int64_t g = newPainter(14);

		CHECK(paintAll(painterOf(g), &p, pixels) == 0);
		CHECK(gvRelease(g) == 0);
		if (i == count) {
			first = residentKB();
		}
	}
	last = residentKB();
	/* (a painter is 80 KB) */
	CHECKF(last - first < 4096 || KEEPS_FREED_MEMORY, "%d painters left %ld KB", count, last - first);
	printf("paint: %d painters made, used and released: %ld KB more\n", count, last - first);
	free(pixels);
	freePicture(&p);
}

/* The columns of pixels (from the left of the cell x) and the lines that
 * differ between two pictures of a row; answers whether there are any */
static int
difference(const Picture *p, const uint32_t *a, const uint32_t *b, int x, int box[4])
{
	int i, k;

	box[0] = box[2] = 1 << 20;
	box[1] = box[3] = -(1 << 20);
	for (k = 0; k < (int)ch; k++) {
		for (i = 0; i < p->columns * (int)cw; i++) {
			if (pixel(p, a, i, k) != pixel(p, b, i, k)) {
				const int at = i - x * (int)cw;

				box[0] = at < box[0] ? at : box[0];
				box[1] = at > box[1] ? at : box[1];
				box[2] = k < box[2] ? k : box[2];
				box[3] = k > box[3] ? k : box[3];
			}
		}
	}
	return box[1] >= box[0];
}

/* An accent stands over its letter: what it adds is in the cell, above or
 * below the letter, also in a font whose marks hang back over the letter
 * before them; and what has no look adds nothing */
static void
testAccents(const char *name, double advance)
{
	const char *const saved = family;
	static const uint32_t marks[] = { 0x301, 0x308, 0x302 };
	uint32_t metrics[3], text[4] = { 'e', 0, 0, 0 };
	int64_t g;
	size_t i;
	int box[4];

	family = name;
	g = newPainter(20);
	for (i = 0; i < 3; i++) {
		Picture with = newPicture(5, 1, 0, 0), without = newPicture(5, 1, 0, 0);
		uint32_t *a = newPixels(&with), *b = newPixels(&without);

		text[1] = marks[i];
		setCell(&with, 2, 0, text, 2, 0xFFFFFF, 0, 0);
		setCell(&without, 2, 0, text, 1, 0xFFFFFF, 0, 0);
		CHECK(paintAll(painterOf(g), &with, a) == 0 && paintAll(painterOf(g), &without, b) == 0);
		CHECKF(difference(&with, a, b, 2, box), "%s: U+%04X is not seen", name, marks[i]);
		CHECKF(box[0] >= 0 && box[1] < (int)cw && box[3] < (int)ascent - 8,
			"%s: U+%04X is at %d..%d, %d..%d", name, marks[i], box[0], box[1], box[2], box[3]);
		/* its middle is that of the letter */
		CHECKF(abs(box[0] + box[1] + 1 - (int)(advance * cw)) <= 5, "%s: U+%04X is at %d..%d of %u pixels", name, marks[i], box[0], box[1], cw);
		/* the letter with joiners, selectors and tags is the letter */
		without.sizes[0] = with.sizes[0] = 0;
		setCell(&with, 2, 0, (const uint32_t[]){ 'e', 0xFE0F, 0x200D, 0xE007F }, 4, 0xFFFFFF, 0, 0);
		CHECK(paintAll(painterOf(g), &with, a) == 0);
		CHECKF(!difference(&with, a, b, 2, box), "%s: something invisible is seen", name);
		free(a);
		free(b);
		freePicture(&with);
		freePicture(&without);
	}
	CHECK(gvRelease(g) == 0);
	CHECK(NEW(name, strlen(name), 14) > 0 && gvReleaseAll() == 1);
	family = saved;
}


/*** The times ***/

enum { RUNS, PLAIN, COLOURS, STYLES, BOXES, LACKING, FAMILY_EMOJI, ACCENTS, NEW_GLYPHS, SCENES };

static const char *const sceneNames[SCENES] = {
	"12 colours a row", "one colour", "a colour per cell", "the same, a style and 3 lines", "box drawing, a colour per cell",
	"glyphs the font lacks, the same", "17 code points the font lacks", "a letter and 16 accents, a colour and a style per cell",
	"the same, no glyph seen before"
};

static Picture
scene(int kind, int columns, int rows)
{
	Picture p = newPicture(columns, rows, 0, 0);
	uint32_t text[GV_MAX_CLUSTER];
	int x, y, i;

	for (y = 0; y < rows; y++) {
		for (x = 0; x < columns; x++) {
			const uint32_t k = (uint32_t)(y * columns + x), color = 0x400000 + k * 7919 % 0xBFFFFF;
			const uint32_t style = k & 3, lines = GV_ATTR_STRIKE | GV_ATTR_OVERLINE | 1 << 8;
			int n = 1;

			text[0] = 33 + k * 31 % 94;
			switch (kind) {
			case RUNS: setCell(&p, x, y, text, 1, 0x808080 + (uint32_t)(x / 10 % 12) * 0x050301, (uint32_t)(x / 10 % 3) * 0x202020, 0); continue;
			case PLAIN: setCell(&p, x, y, text, 1, 0xFFFFFF, 0, 0); continue;
			case COLOURS: setCell(&p, x, y, text, 1, color, color >> 2, 0); continue;
			case STYLES: setCell(&p, x, y, text, 1, color, color >> 2, style | lines); continue;
			case BOXES: text[0] = 0x2500 + k % 128; setCell(&p, x, y, text, 1, color, color >> 2, 0); continue;
			case LACKING: text[0] = 0x4E00 + k % 5000; setCell(&p, x, y, text, 1, color, color >> 2, style | lines); continue;
			case FAMILY_EMOJI:
				for (n = 0; n < GV_MAX_CLUSTER; n++) {
					text[n] = 0x1F300 + (k + (uint32_t)n) % 700;
				}
				break;
			default:
				for (n = 1; n < GV_MAX_CLUSTER; n++) {
					text[n] = 0x300 + (k + (uint32_t)n * 5) % 0x50;
				}
				if (kind == NEW_GLYPHS) {
					/* (in a font size of its own: the glyphs of a font stay with cairo) */
					text[0] = 0xC0 + k % 0x200;
				}
			}
			i = n;
			setCell(&p, x, y, text, i, color, color >> 2, style | lines);
		}
	}
	return p;
}

/* Answers the slowest row, and the whole screen in *whole: the best of three,
 * but for glyphs that are new only once */
static double
timeScene(int kind, int columns, int rows, double *whole)
{
	static double fresh = 14.0;
	const int64_t g = newPainter(kind == NEW_GLYPHS ? (fresh += 0.01) : 14);
	Picture p = scene(kind, columns, rows);
	uint32_t *pixels = newPixels(&p);
	double slowest = 1e9;
	int y, k;

	*whole = 1e9;
	for (k = 0; k < (kind == NEW_GLYPHS ? 1 : 3); k++) {
		double worst = 0, start, one;

		if (kind != NEW_GLYPHS) {
			start = cpuMs();
			CHECK(paintAll(painterOf(g), &p, pixels) == 0);
			one = cpuMs() - start;
			*whole = one < *whole ? one : *whole;
		}
		start = cpuMs();
		for (y = 0; y < p.rows; y++) {
			const double from = cpuMs();

			p.dirty[0] = (uint32_t)y;
			CHECK(paint(painterOf(g), &p, pixels, 1) == 0);
			one = cpuMs() - from;
			worst = one > worst ? one : worst;
		}
		if (kind == NEW_GLYPHS) {
			*whole = cpuMs() - start;
		}
		slowest = worst < slowest ? worst : slowest;
	}
	CHECK(gvRelease(g) == 0);
	free(pixels);
	freePicture(&p);
	return slowest;
}

static void
testTimes(void)
{
	static const int sizes[][2] = { { 120, 40 }, { 480, 135 }, { 640, 180 } };
	int s, kind;

	printf("%-54s %9s %9s %9s %9s %9s\n", "paint, CPU ms", "120 x 40", "480 x 135", "640 x 180", "a row 120", "a row 640");
	for (kind = 0; kind < SCENES; kind++) {
		double whole[3], slowest[3];

		for (s = 0; s < 3; s++) {
			char name[100];
			int misses = 0;

			snprintf(name, sizeof name, "a row of %d cells, %s", sizes[s][0], sceneNames[kind]);
			do {
				slowest[s] = timeScene(kind, sizes[s][0], sizes[s][1], &whole[s]);
			} while (againAfter(slowest[s], kind == NEW_GLYPHS ? 100 : 25, name, &misses));
			CHECKF(misses < LIMIT_RUNS, "%s: over the limit in each of %d runs", name, LIMIT_RUNS);
		}
		printf("%-54s %9.2f %9.2f %9.2f %9.3f %9.3f\n", sceneNames[kind], whole[0], whole[1], whole[2], slowest[0], slowest[2]);
	}
}

static void
testWithAnyCairo(int rounds)
{
	testPainters();
	testRows(rounds);
	testClusters();
	testRefusals();
	testHostile(rounds * 4);
	testPlaces();
	testSameLetter();
	testNoCharacters();
	testTerminal(rounds / 4);
}

int
main(int argc, char **argv)
{
	const gvHost host = { .seed = 1, .load = load, .find = find };
	const char *cairo = argc > 2 ? argv[2] : "";
	const int hasLimit = argc > 3 && strcmp(argv[3], "limit") == 0;
	int version;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc < 3) {
		fprintf(stderr, "painttest FAMILY CAIRO [limit]\n");
		return 2;
	}
	family = argv[1];
	gvEngineInit(&host);
	testBinding();
	testFailures();
	testClusterPlaces();
	testWithAnyCairo(400);
	CHECK(fakecairo_objects() == 0);
	printf("paint: with the stand-in for cairo: %ld checks, %ld failures\n", checks, failures);
	if (*cairo != 0) {
		const int64_t old = newPainter(14);
		Picture p = newPicture(3, 1, 0, 0);
		uint32_t *pixels = newPixels(&p);

		version = bind(cairo);
		CHECKF(version >= 11600, "%s: %d", cairo, version);
		if (version < 11600) {
			return 1;
		}
		printf("paint: with cairo %d.%d.%d\n", version / 10000, version / 100 % 100, version % 100);
		/* a painter keeps the library that it was made with */
		CHECK(paintAll(painterOf(old), &p, pixels) == 0 && gvRelease(old) == 0 && fakecairo_objects() == 0);
		free(pixels);
		freePicture(&p);
		testWithAnyCairo(400);
		testManyPainters(1000);
		testAccents(family, 1);
		if (strcmp(family, "DejaVu Sans Mono") == 0) {
			/* (the same package has it; an e is 0.72 of an M there) */
			testAccents("DejaVu Sans", 0.72);
		}
		if (hasLimit) {
			testTimes();
		}
	}
	CHECK(gvReleaseAll() == 0);
	CHECK(gvEngineShutdown() == 1);
	printf("painttest: %ld checks, %ld failures\n", checks, failures);
	return failures != 0;
}
