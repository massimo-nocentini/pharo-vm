/* gvPaint.c -- the painter of the GhosttyPlugin's engine: draws rows of a
 * terminal's grid into the pixels of a 32-bit Form, with the glyphs of cairo
 * (gvCairo.h) and everything else, which is made of whole pixels, by itself.
 *
 * A painter holds one font in four styles, the size of its cell, and the
 * glyphs of the code points seen last.  A surface over the pixels and its
 * context live while a row is drawn: no pointer into the image is kept, and
 * none of cairo reaches it.
 *
 * Each row is drawn whole and nothing of it leaves the row, so painting some
 * rows gives the pixels that painting all would give them.  Therefore a row has
 * a surface of its own.  (Not a clip: where cairo 1.18 smooths for an LCD, it
 * can write one pixel to the right of the clip.)
 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gvCairo.h"

#define STYLES 4		/* GV_ATTR_BOLD | GV_ATTR_ITALIC */
#define CACHED 1024		/* code points of a style, by their low bits */
#define RUN 512			/* glyphs of one call of cairo */
#define LARGEST 32767		/* pixels that cairo can address */
#define DECORATIONS (GV_ATTR_UNDERLINE | GV_ATTR_STRIKE | GV_ATTR_OVERLINE)
#define NO_CODE_POINT 0xFFFFFFFFu
#define REPLACEMENT 0xFFFD

typedef struct {
	uint32_t codePoint;
	uint32_t index;		/* of the glyph; 0: the font has none, and shows a box */
	int isMeasured;
	int columns;		/* that the terminal gives the code point: 0 for a mark */
	double advance;
	double left, right;	/* its ink, from its origin on */
} Glyph;

struct gvPainter {
	gvCairo cairo;		/* that of its fonts: gvCairoBind may have found another since */
	gvFont *fonts[STYLES];
	int cellWidth, cellHeight, ascent;
	Glyph glyphs[STYLES][CACHED];
	gvGlyph run[RUN];
};

/* One call of gvPainterPaint */
typedef struct {
	gvPainter *p;
	const gvPicture *picture;
	int width;		/* of the pixels */
	int gridWidth;		/* columns * cellWidth */
	gvStatus status;	/* the first failure of a font */
	/* the row */
	uint32_t *pixels;	/* its first one */
	gvSurface *surface;
	gvContext *cr;
	int style;		/* the font and the colour that cr has, or -1 */
	int64_t color;
	const uint32_t *cells;
	uint32_t firstCell;
	const uint8_t *records;	/* the clusters from its first one on, or NULL */
} Canvas;


/*** Text ***/

/* The next code point of UTF-8, or -1 when it is malformed */
static int32_t
nextCodePoint(const uint8_t **text, const uint8_t *end)
{
	static const int32_t least[] = { 0, 0x80, 0x800, 0x10000 };
	const uint8_t *s = *text;
	int32_t c = *s++;
	int more, i;

	if (c >= 0x80) {
		more = c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : 0;
		if (more == 0 || end - s < more) {
			return -1;
		}
		c &= 0x3F >> more;
		for (i = 0; i < more; i++) {
			if ((*s & 0xC0) != 0x80) {
				return -1;
			}
			c = c << 6 | (*s++ & 0x3F);
		}
		if (c < least[more] || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) {
			return -1;
		}
	}
	*text = s;
	return c;
}

static int
putUtf8(uint32_t c, char *out)
{
	if (c < 0x80) {
		out[0] = (char)c;
		return 1;
	}
	if (c < 0x800) {
		out[0] = (char)(0xC0 | c >> 6);
		out[1] = (char)(0x80 | (c & 0x3F));
		return 2;
	}
	if (c < 0x10000) {
		out[0] = (char)(0xE0 | c >> 12);
		out[1] = (char)(0x80 | (c >> 6 & 0x3F));
		out[2] = (char)(0x80 | (c & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | c >> 18);
	out[1] = (char)(0x80 | (c >> 12 & 0x3F));
	out[2] = (char)(0x80 | (c >> 6 & 0x3F));
	out[3] = (char)(0x80 | (c & 0x3F));
	return 4;
}

/* Code points that say something about their neighbours and have no look of
 * their own (Default_Ignorable_Code_Point of Unicode): joiners, variation
 * selectors, tags.  A font without them would show a box over the letter. */
static int
isInvisible(uint32_t c)
{
	static const uint32_t ranges[][2] = {
		{ 0xAD, 0xAD }, { 0x34F, 0x34F }, { 0x61C, 0x61C }, { 0x115F, 0x1160 }, { 0x17B4, 0x17B5 }, { 0x180B, 0x180F },
		{ 0x200B, 0x200F }, { 0x202A, 0x202E }, { 0x2060, 0x206F }, { 0x3164, 0x3164 }, { 0xFE00, 0xFE0F },
		{ 0xFEFF, 0xFEFF }, { 0xFFA0, 0xFFA0 }, { 0xFFF0, 0xFFF8 }, { 0x1BCA0, 0x1BCA3 }, { 0x1D173, 0x1D17A },
		{ 0xE0000, 0xE0FFF }
	};
	size_t i;

	for (i = 0; i < sizeof ranges / sizeof ranges[0]; i++) {
		if (c <= ranges[i][1]) {
			return c >= ranges[i][0];
		}
	}
	return 0;
}

/* Code points that are no characters.  A program can print most of them; cairo
 * 1.17.4 refuses a text with one, and the font is in error from then on. */
static int
isNoCharacter(uint32_t c)
{
	return c > 0x10FFFF || (c >= 0xD800 && c < 0xE000) || (c >= 0xFDD0 && c <= 0xFDEF) || (c & 0xFFFE) == 0xFFFE;
}

static uint32_t
word(const uint8_t *bytes)
{
	uint32_t w;

	memcpy(&w, bytes, sizeof w);
	return w;
}

/* The record after the one at r (the last one may lack its padding) */
static const uint8_t *
nextRecord(const uint8_t *r, const uint8_t *end)
{
	const size_t size = 8 + (((size_t)word(r + 4) + 3) & ~(size_t)3);

	return size < (size_t)(end - r) ? r + size : end;
}

/* Whether the clusters are records as gvTermFrame writes them, by ascending
 * cells.  starts gets, for each row, the offset of its first one + 1. */
static int
checkClusters(const gvPicture *picture, uint32_t *starts)
{
	const uint8_t *r = picture->clusters, *end = r != NULL ? r + picture->clusterBytes : NULL;
	const int64_t cells = (int64_t)picture->columns * picture->rows;
	int64_t last = -1;

	for (; r < end; r = nextRecord(r, end)) {
		const uint8_t *text = r + 8, *textEnd;
		uint32_t cell, size, row;
		int n = 0;

		if (end - r < 8) {
			return 0;
		}
		cell = word(r);
		size = word(r + 4);
		if (cell <= last || cell >= cells || size > (size_t)(end - text) || size > 4 * GV_MAX_CLUSTER) {
			return 0;
		}
		for (textEnd = text + size; text < textEnd; n++) {
			if (nextCodePoint(&text, textEnd) <= 0) {
				return 0;
			}
		}
		if (n < 2 || n > GV_MAX_CLUSTER) {
			return 0;
		}
		last = cell;
		row = cell / (uint32_t)picture->columns;
		if (starts[row] == 0) {
			starts[row] = (uint32_t)(r - picture->clusters) + 1;
		}
	}
	return 1;
}


/*** Fonts ***/

/* Whole pixels, for a font that says anything */
static int
pixelsOf(double length, int least)
{
	return !(length > least) ? least : length >= LARGEST ? LARGEST : (int)ceil(length);
}

GV_API void
gvPainterFree(gvPainter *p)
{
	int i;

	for (i = 0; i < STYLES; i++) {
		if (p->fonts[i] != NULL) {
			p->cairo.scaled_font_destroy(p->fonts[i]);
		}
	}
	free(p);
}

/* As a new context over pixels would have them: the options of the surface
 * hint the metrics, so the advance of a letter is a whole number of pixels */
static gvStatus
openFonts(gvPainter *p, const char *family, double size)
{
	const gvCairo *c = &p->cairo;
	const gvMatrix scale = { .xx = size, .yy = size }, identity = { .xx = 1, .yy = 1 };
	gvSurface *surface = c->image_surface_create(GV_CAIRO_ARGB32, 1, 1);
	gvFontOptions *options = c->font_options_create();
	gvStatus status = 0;
	int i;

	c->surface_get_font_options(surface, options);
	for (i = 0; i < STYLES && status == 0; i++) {
		gvFace *face = c->toy_font_face_create(family, (gvSlant)((i & GV_ATTR_ITALIC) != 0), (gvWeight)((i & GV_ATTR_BOLD) != 0));

		p->fonts[i] = c->scaled_font_create(face, &scale, &identity, options);
		status = c->scaled_font_status(p->fonts[i]);
		c->font_face_destroy(face);
	}
	c->font_options_destroy(options);
	c->surface_destroy(surface);
	return status;
}

static Glyph *
glyphOf(Canvas *v, int style, uint32_t codePoint)
{
	gvPainter *p = v->p;
	Glyph *g = &p->glyphs[style][codePoint % CACHED];
	gvGlyph room[4], *glyphs = room;
	char text[4];
	int count = 4;
	gvStatus status;

	if (isNoCharacter(codePoint)) {		/* (first: NO_CODE_POINT is one) */
		return glyphOf(v, style, REPLACEMENT);
	}
	if (g->codePoint == codePoint) {
		return g;
	}
	memset(g, 0, sizeof *g);
	g->codePoint = codePoint;
	status = p->cairo.scaled_font_text_to_glyphs(p->fonts[style], 0, 0, text, putUtf8(codePoint, text), &glyphs, &count,
		NULL, NULL, NULL);
	if (status != 0) {
		g->codePoint = NO_CODE_POINT;
		if (v->status == 0) {
			v->status = status;
		}
		return g;
	}
	if (count > 0) {
		g->index = (uint32_t)glyphs[0].index;
	}
	if (glyphs != room) {
		p->cairo.glyph_free(glyphs);
	}
	return g;
}

/* What the place of a glyph in a cluster depends on */
static void
measure(gvPainter *p, int style, Glyph *g)
{
	const gvGlyph glyph = { .index = g->index };
	gvTextExtents extents = { 0 };

	if (!g->isMeasured) {
		p->cairo.scaled_font_glyph_extents(p->fonts[style], &glyph, 1, &extents);
		g->columns = gvColumns(g->codePoint);
		g->advance = extents.x_advance;
		g->left = extents.x_bearing;
		g->right = extents.x_bearing + extents.width;
		g->isMeasured = 1;
	}
}

/* Whether it stands beside the code points before it in the cell: a letter, a
 * vowel sign, half a flag; not a mark, nor the parts of other emojis */
static int
hasOwnPlace(const Glyph *g)
{
	return g->columns == 1 || (g->codePoint >= 0x1F1E6 && g->codePoint <= 0x1F1FF);
}

/* Where a mark goes, from the origin of its letter on.  Where its ink is
 * depends on the font: in a cell of its own, left of the origin (the mark
 * would be drawn after its letter), or around the origin, and one font can
 * have both of the last two.  What a font says about a mark over a certain
 * letter is not read: that would be shaping. */
static double
placeOfMark(const Glyph *mark, double advance)
{
	const uint32_t c = mark->codePoint;
	const double middle = (mark->left + mark->right) / 2;

	/* the horn of Vietnamese and others that stand at the right of a letter */
	if (mark->advance == 0 && (c == 0x315 || c == 0x31A || c == 0x31B || c == 0x322 || c == 0x358)) {
		return advance - mark->right;
	}
	if (mark->left >= 0 || (mark->advance != 0 && middle > 0)) {
		return 0;
	}
	if (c >= 0x35C && c <= 0x362) {		/* over two letters */
		return advance - middle;
	}
	/* the diacritics of Latin, Greek and Cyrillic, and of symbols */
	if ((c >= 0x300 && c < 0x370) || (c >= 0x483 && c < 0x48A) || (c >= 0x1AB0 && c < 0x1B00) || (c >= 0x1DC0 && c < 0x1E00)
	    || (c >= 0x20D0 && c < 0x2100)) {
		return advance / 2 - middle;
	}
	/* the vowels of Thai and of India: where their font expects them */
	return advance;
}

GV_API int64_t
gvPainterNew(const uint8_t *family, size_t size, double fontSize, uint32_t metrics[3])
{
	const gvCairo *cairo = gvCairoBound();
	const uint8_t *s, *end = family + size;
	gvFontExtents extents = { 0 };
	gvTextExtents letter = { 0 };
	gvStatus status;
	gvGlyph m = { 0 };
	Canvas v = { 0 };
	gvPainter *p;
	char *name;
	int code, i, k;

	/* (false for a NaN) */
	if (size == 0 || !(fontSize >= GV_MIN_FONT && fontSize <= GV_MAX_FONT)) {
		return GV_E_ARGUMENT;
	}
	for (s = family; s < end; ) {
		if (nextCodePoint(&s, end) <= 0) {
			return GV_E_ARGUMENT;
		}
	}
	if (cairo == NULL) {
		return GV_E_UNSUPPORTED;
	}
	if (gvLive(GV_KIND_PAINTER) >= GV_MAX_PAINTERS) {
		return GV_E_LIMIT;
	}
	if ((code = gvHandleReserve()) != 0) {
		return code;
	}
	p = calloc(1, sizeof *p);
	name = malloc(size + 1);
	if (p == NULL || name == NULL) {
		free(p);
		free(name);
		return GV_E_NOMEM;
	}
	memcpy(name, family, size);
	name[size] = 0;
	p->cairo = *cairo;
	for (i = 0; i < STYLES; i++) {
		for (k = 0; k < CACHED; k++) {
			p->glyphs[i][k].codePoint = NO_CODE_POINT;
		}
	}
	status = openFonts(p, name, fontSize);
	free(name);
	if (status == 0) {
		p->cairo.scaled_font_extents(p->fonts[0], &extents);
		v.p = p;
		m.index = glyphOf(&v, 0, 'M')->index;
		p->cairo.scaled_font_glyph_extents(p->fonts[0], &m, 1, &letter);
		status = v.status != 0 ? v.status : p->cairo.scaled_font_status(p->fonts[0]);
	}
	if (status != 0) {
		gvPainterFree(p);
		return status == GV_CAIRO_NO_MEMORY ? GV_E_NOMEM : -(int64_t)status;
	}
	metrics[0] = (uint32_t)(p->cellWidth = pixelsOf(letter.x_advance, 1));
	metrics[2] = (uint32_t)(p->ascent = pixelsOf(extents.ascent, 0));
	metrics[1] = (uint32_t)(p->cellHeight = p->ascent + pixelsOf(extents.descent, 1));
	return gvHandleNew(GV_KIND_PAINTER, p);
}


/*** Drawing ***/

/* The part of a rectangle that is in the row; y counts from the row's top.
 * Between pixelsBegin() and pixelsEnd(): cairo has to know. */
static void
fill(Canvas *v, int x, int y, int width, int height, uint32_t color)
{
	const int right = x + width < v->gridWidth ? x + width : v->gridWidth;
	const int bottom = y + height < v->p->cellHeight ? y + height : v->p->cellHeight;
	int i;

	for (y = y < 0 ? 0 : y; y < bottom; y++) {
		uint32_t *line = v->pixels + (size_t)y * (size_t)v->width;

		for (i = x; i < right; i++) {
			line[i] = 0xFF000000u | color;
		}
	}
}

static void
pixelsBegin(Canvas *v)
{
	v->p->cairo.surface_flush(v->surface);
}

static void
pixelsEnd(Canvas *v)
{
	v->p->cairo.surface_mark_dirty_rectangle(v->surface, 0, 0, v->gridWidth, v->p->cellHeight);
}

static void
showGlyphs(Canvas *v, int count, int style, uint32_t color)
{
	const gvCairo *c = &v->p->cairo;

	if (count == 0) {
		return;
	}
	if (v->style != style) {
		c->set_scaled_font(v->cr, v->p->fonts[style]);
		v->style = style;
	}
	if (v->color != color) {
		c->set_source_rgb(v->cr, (color >> 16 & 255) / 255.0, (color >> 8 & 255) / 255.0, (color & 255) / 255.0);
		v->color = color;
	}
	c->show_glyphs(v->cr, v->p->run, count);
}

static void
drawDecorations(Canvas *v, int x, int columns, uint32_t attributes, uint32_t color)
{
	const int left = x * v->p->cellWidth, width = columns * v->p->cellWidth, ascent = v->p->ascent;

	if ((attributes & DECORATIONS) == 0) {
		return;
	}
	pixelsBegin(v);
	if ((attributes & GV_ATTR_UNDERLINE) != 0) {
		fill(v, left, ascent + 1, width, 1, color);
	}
	if ((attributes & GV_ATTR_STRIKE) != 0) {
		fill(v, left, ascent * 2 / 3, width, 1, color);
	}
	if ((attributes & GV_ATTR_OVERLINE) != 0) {
		fill(v, left, 0, width, 1, color);
	}
	pixelsEnd(v);
}

static int
isBlank(const uint32_t *cell)
{
	return cell[0] == 0 || cell[0] == ' ';
}

/* The code points of a cell of the row, GV_MAX_CLUSTER at most.  *records is
 * moved to the cell's record, if it has one, for the cells after it. */
static int
textOf(Canvas *v, int x, const uint8_t **records, uint32_t *text)
{
	const uint8_t *end, *r = *records, *s;
	const uint32_t *cell = v->cells + (size_t)x * GV_CELL_WORDS;
	int n = 0;

	if ((cell[3] & GV_ATTR_CLUSTER) != 0 && r != NULL) {
		end = v->picture->clusters + v->picture->clusterBytes;
		while (r < end && word(r) < v->firstCell + (uint32_t)x) {
			r = nextRecord(r, end);
		}
		*records = r;
		if (r < end && word(r) == v->firstCell + (uint32_t)x) {
			for (s = r + 8, end = s + word(r + 4); s < end; ) {
				text[n++] = (uint32_t)nextCodePoint(&s, end);
			}
			return n;
		}
	}
	text[0] = cell[0];
	return 1;
}

/* One cell by itself.  Of several code points, those with a width of their own
 * (a consonant and its vowel sign, the two letters of a flag) stand one after
 * the other, and overlap evenly where the cell is too narrow for them; the
 * marks go to the one before them, and the parts of an emoji over its first. */
static void
drawCell(Canvas *v, int x, const uint8_t **records, uint32_t color)
{
	gvPainter *p = v->p;
	const uint32_t attributes = v->cells[(size_t)x * GV_CELL_WORDS + 3];
	const int style = (int)(attributes & (GV_ATTR_BOLD | GV_ATTR_ITALIC));
	const int room = (attributes >> GV_ATTR_WIDE_SHIFT & 3) == GV_WIDE ? 2 * p->cellWidth : p->cellWidth;
	uint32_t text[GV_MAX_CLUSTER];
	/* (copies: two code points of the cell can have the same place in p->glyphs) */
	Glyph glyphs[GV_MAX_CLUSTER];
	const int size = textOf(v, x, records, text);
	double total = 0, last = 0, squeeze = 1, pen = 0, letter = 0, advance = 0;
	int i, n = 0, count = 0;

	for (i = 0; i < size; i++) {
		Glyph *g;

		if (i > 0 && isInvisible(text[i])) {
			continue;
		}
		g = glyphOf(v, style, text[i] != 0 ? text[i] : ' ');
		if (size > 1) {
			measure(p, style, g);
			if (n == 0 || hasOwnPlace(g)) {
				total += last = g->advance;
			}
		}
		glyphs[n++] = *g;
	}
	if (total > room && total > last) {
		squeeze = last < room ? (room - last) / (total - last) : 0;
	}
	for (i = 0; i < n; i++) {
		const Glyph *g = &glyphs[i];
		double place = 0;

		if (size > 1) {
			if (i == 0 || hasOwnPlace(g)) {
				place = letter = pen * squeeze;
				advance = g->advance;
				pen += advance;
			} else if (g->columns == 0) {
				place = letter + placeOfMark(g, advance);
			}
		}
		if (g->codePoint != ' ') {
			p->run[count++] = (gvGlyph){ .index = g->index, .x = x * p->cellWidth + floor(place + 0.5), .y = p->ascent };
		}
	}
	showGlyphs(v, count, style, color);
	drawDecorations(v, x, 1, attributes, color);
}

/* The ASCII cells from x on that look the same; answers the column after them */
static int
drawRun(Canvas *v, int x)
{
	gvPainter *p = v->p;
	const uint32_t *first = v->cells + (size_t)x * GV_CELL_WORDS, *cell = first;
	const int start = x, style = (int)(first[3] & (GV_ATTR_BOLD | GV_ATTR_ITALIC));
	int count = 0;

	do {
		if (!isBlank(cell)) {
			if (count == RUN) {
				showGlyphs(v, count, style, first[1]);
				count = 0;
			}
			p->run[count++] = (gvGlyph){ .index = glyphOf(v, style, cell[0])->index, .x = x * p->cellWidth, .y = p->ascent };
		}
		x++;
		cell += GV_CELL_WORDS;
	} while (x < v->picture->columns && cell[0] <= '~' && cell[1] == first[1] && cell[3] == first[3]);
	showGlyphs(v, count, style, first[1]);
	drawDecorations(v, start, x - start, first[3], first[1]);
	return x;
}

static void
drawCursor(Canvas *v)
{
	const uint32_t *cursor = v->picture->cursor;
	const int x = (int)cursor[0], left = x * v->p->cellWidth, height = v->p->cellHeight;
	const uint32_t *cell = v->cells + (size_t)x * GV_CELL_WORDS, color = cursor[3];
	const int width = (cell[3] >> GV_ATTR_WIDE_SHIFT & 3) == GV_WIDE ? 2 * v->p->cellWidth : v->p->cellWidth;
	const uint8_t *records = v->records;

	pixelsBegin(v);
	switch (cursor[2]) {
	case GV_CURSOR_BAR: fill(v, left, 0, 2, height, color); break;
	case GV_CURSOR_UNDERLINE: fill(v, left, height - 2, width, 2, color); break;
	case GV_CURSOR_BLOCK: fill(v, left, 0, width, height, color); break;
	case GV_CURSOR_HOLLOW:
		fill(v, left, 0, width, 1, color);
		fill(v, left, height - 1, width, 1, color);
		fill(v, left, 0, 1, height, color);
		fill(v, left + width - 1, 0, 1, height, color);
		break;
	}
	pixelsEnd(v);
	if (cursor[2] == GV_CURSOR_BLOCK) {
		drawCell(v, x, &records, cell[2]);
	}
}

/* The row y, whose surface v has */
static void
drawRow(Canvas *v, uint32_t y, const uint32_t *starts)
{
	const gvPicture *picture = v->picture;
	const int columns = picture->columns, height = v->p->cellHeight;
	const uint8_t *records;
	int x, start;

	v->firstCell = y * (uint32_t)columns;
	v->cells = picture->grid + (size_t)v->firstCell * GV_CELL_WORDS;
	v->records = records = starts != NULL && starts[y] != 0 ? picture->clusters + starts[y] - 1 : NULL;

	pixelsBegin(v);
	for (x = 0; x < columns; ) {
		const uint32_t background = v->cells[(size_t)x * GV_CELL_WORDS + 2];

		for (start = x++; x < columns && v->cells[(size_t)x * GV_CELL_WORDS + 2] == background; x++) {
		}
		fill(v, start * v->p->cellWidth, 0, (x - start) * v->p->cellWidth, height, background);
	}
	pixelsEnd(v);

	for (x = 0; x < columns; ) {
		const uint32_t *cell = v->cells + (size_t)x * GV_CELL_WORDS;

		if (cell[0] > '~' || (cell[3] & GV_ATTR_CLUSTER) != 0) {
			drawCell(v, x++, &records, cell[1]);
		} else if (isBlank(cell) && (cell[3] & DECORATIONS) == 0) {
			x++;
		} else {
			x = drawRun(v, x);
		}
	}
	if (picture->cursor[2] != GV_CURSOR_NONE && picture->cursor[1] == y) {
		drawCursor(v);
	}
}

GV_API int
gvPainterPaint(gvPainter *p, uint32_t *pixels, int width, int height, const gvPicture *picture)
{
	const gvCairo *c = &p->cairo;
	const uint32_t *cursor = picture->cursor;
	Canvas v = {
		.p = p, .picture = picture, .width = width
	};
	uint32_t *starts = NULL;
	gvStatus status = 0;
	size_t i;

	if ((int64_t)picture->columns * p->cellWidth > width || (int64_t)picture->rows * p->cellHeight > height
	    || cursor[2] > GV_CURSOR_HOLLOW) {
		return GV_E_ARGUMENT;
	}
	v.gridWidth = picture->columns * p->cellWidth;
	if (cursor[2] != GV_CURSOR_NONE && (cursor[0] >= (uint32_t)picture->columns || cursor[1] >= (uint32_t)picture->rows)) {
		return GV_E_INDEX;
	}
	for (i = 0; i < picture->count; i++) {
		if (picture->dirtyRows[i] >= (uint32_t)picture->rows) {
			return GV_E_INDEX;
		}
	}
	if (picture->clusterBytes != 0) {
		if ((starts = calloc((size_t)picture->rows, sizeof *starts)) == NULL) {
			return GV_E_NOMEM;
		}
		if (picture->clusterBytes >= UINT32_MAX || !checkClusters(picture, starts)) {
			free(starts);
			return GV_E_INDEX;
		}
	}

	for (i = 0; i < picture->count && status == 0; i++) {
		const uint32_t y = picture->dirtyRows[i];

		v.pixels = pixels + (size_t)y * (size_t)p->cellHeight * (size_t)width;
		v.surface = c->image_surface_create_for_data((unsigned char *)v.pixels, GV_CAIRO_ARGB32, v.gridWidth, p->cellHeight, width * 4);
		v.cr = c->create(v.surface);
		v.style = -1;
		v.color = -1;
		status = c->surface_status(v.surface);
		if (status == 0) {
			status = c->status(v.cr);
		}
		if (status == 0) {
			drawRow(&v, y, starts);
			status = v.status != 0 ? v.status : c->status(v.cr);
		}
		c->destroy(v.cr);
		c->surface_finish(v.surface);
		c->surface_destroy(v.surface);
	}
	free(starts);
	return -(int)status;
}
