/* fakecairo.c -- see fakecairo.h */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gvCairo.h"
#include "fakecairo.h"

#define MAGIC 0x4B1D
#define INVALID_STRING 8

/* Every object of cairo here */
typedef struct {
	int magic, kind, references;
	gvStatus status;
	/* a surface */
	uint32_t *pixels;
	int width, height, stride, isFinished;
	/* a face */
	int style;
	/* a font */
	double size;
	/* a context */
	void *target, *font;
	uint32_t color;
} Object;

enum { SURFACE = 1, CONTEXT, OPTIONS, FACE, FONT };

static long live[FONT + 1];
static long failAt = -1;
static int failWith;

static void
wrong(const char *what)
{
	fprintf(stderr, "fakecairo: %s\n", what);
	abort();
}

/* The status of a call that can fail */
static gvStatus
outcome(void)
{
	if (failAt < 0) {
		return 0;
	}
	return failAt-- == 0 ? (gvStatus)failWith : 0;
}

static Object *
make(int kind)
{
	Object *o = calloc(1, sizeof *o);

	o->magic = MAGIC;
	o->kind = kind;
	o->references = 1;
	live[kind]++;
	return o;
}

static Object *
use(const void *object, int kind)
{
	Object *o = (Object *)object;

	if (o == NULL || o->magic != MAGIC || o->kind != kind || o->references < 1) {
		wrong("an object that is not alive, or of another kind");
	}
	return o;
}

static void
drop(void *object, int kind)
{
	Object *o = use(object, kind);

	if (--o->references == 0) {
		live[kind]--;
		o->magic = 0;
		free(o);
	}
}

static int f_version(void) { return FAKECAIRO_VERSION; }
static int oldVersion(void) { return 11514; }

static gvSurface *
f_image_surface_create(gvFormat format, int width, int height)
{
	Object *o = make(SURFACE);

	(void)format;
	o->width = width;
	o->height = height;
	o->status = outcome();
	return (gvSurface *)o;
}

static gvSurface *
f_image_surface_create_for_data(unsigned char *data, gvFormat format, int width, int height, int stride)
{
	Object *o = make(SURFACE);

	if (data == NULL || format != GV_CAIRO_ARGB32 || stride < width * 4 || stride % 4 != 0) {
		wrong("the arguments of a surface");
	}
	o->pixels = (uint32_t *)(void *)data;
	o->width = width;
	o->height = height;
	o->stride = stride / 4;
	o->status = width > 32767 || height > 32767 ? (gvStatus)32 : outcome();
	return (gvSurface *)o;
}

static gvStatus f_surface_status(gvSurface *s) { return use(s, SURFACE)->status; }
static void f_surface_get_font_options(gvSurface *s, gvFontOptions *o) { use(s, SURFACE); use(o, OPTIONS); }
static void f_surface_flush(gvSurface *s) { if (use(s, SURFACE)->isFinished) wrong("flush after finish"); }
static void f_surface_finish(gvSurface *s) { use(s, SURFACE)->isFinished = 1; }
static void f_surface_destroy(gvSurface *s) { drop(s, SURFACE); }

static void
f_surface_mark_dirty_rectangle(gvSurface *surface, int x, int y, int width, int height)
{
	const Object *s = use(surface, SURFACE);

	if (s->isFinished || x < 0 || y < 0 || width < 0 || height < 0 || x + width > s->width || y + height > s->height) {
		wrong("a dirty rectangle outside its surface");
	}
}

static gvContext *
f_create(gvSurface *target)
{
	Object *o = make(CONTEXT);

	o->target = use(target, SURFACE);
	((Object *)o->target)->references++;
	o->status = ((Object *)o->target)->status;
	if (o->status == 0) {
		o->status = outcome();
	}
	return (gvContext *)o;
}

static gvStatus f_status(gvContext *cr) { return use(cr, CONTEXT)->status; }

static void
f_destroy(gvContext *cr)
{
	Object *o = use(cr, CONTEXT);

	drop(o->target, SURFACE);
	if (o->font != NULL) {
		drop(o->font, FONT);
	}
	drop(cr, CONTEXT);
}

static void
f_set_source_rgb(gvContext *cr, double red, double green, double blue)
{
	use(cr, CONTEXT)->color = 0xFF000000u | (uint32_t)lround(red * 255) << 16 | (uint32_t)lround(green * 255) << 8 | (uint32_t)lround(blue * 255);
}

static void
f_set_scaled_font(gvContext *cr, const gvFont *font)
{
	Object *o = use(cr, CONTEXT), *f = use(font, FONT);

	f->references++;
	if (o->font != NULL) {
		drop(o->font, FONT);
	}
	o->font = f;
	if (o->status == 0) {
		o->status = f->status;
	}
}

/* The ink of a glyph, and how far it moves the next one */
typedef struct { int left, right; double advance; } Ink;

static Ink
inkOf(unsigned long c)
{
	if (c == 0x31B) {			/* right of the origin, but at the left of a letter: the horn of Cousine */
		return (Ink){ 0, 2, 0 };
	}
	if (c >= 0x35C && c <= 0x362) {		/* two letters wide, and not around the origin (Cousine) */
		return (Ink){ -2, 10, 0 };
	}
	if (c >= 0x320 && c < 0x330) {		/* around the origin (Cousine) */
		return (Ink){ -3, 3, 0 };
	}
	if (c >= 0x330 && c < 0x340) {		/* in a cell of its own, which it leaves (Code New Roman) */
		return (Ink){ -1, 6, 7.5 };
	}
	if ((c >= 0x300 && c < 0x370) || c == 0xE34) {	/* left of the origin: to be drawn after a letter (DejaVu Sans) */
		return (Ink){ -6, -2, 0 };
	}
	return (Ink){ -1, 9, 7.5 };
}

static gvGlyph shown[20];
static int shownCount;

static void
f_show_glyphs(gvContext *cr, const gvGlyph *glyphs, int count)
{
	Object *o = use(cr, CONTEXT), *s = use(o->target, SURFACE);
	const Object *font = use(o->font, FONT);
	int i, x, y;

	if (glyphs == NULL || count < 1) {
		wrong("no glyphs");
	}
	if (o->status == 0) {
		o->status = outcome();
	}
	if (o->status != 0) {
		return;
	}
	shownCount = count < 20 ? count : 20;
	memcpy(shown, glyphs, (size_t)shownCount * sizeof *shown);
	for (i = 0; i < count; i++) {
		const Ink ink = inkOf(glyphs[i].index);
		const int left = (int)glyphs[i].x + ink.left, right = (int)glyphs[i].x + ink.right;

		for (y = (int)glyphs[i].y - 14; y < (int)glyphs[i].y + 5; y++) {
			for (x = left; x < right; x++) {
				if (x >= 0 && x < s->width && y >= 0 && y < s->height
				    && ((unsigned)(x - left) + 3 * (unsigned)(y - (int)glyphs[i].y + 14) + glyphs[i].index + (unsigned)font->style) % 5 < 2) {
					s->pixels[(size_t)y * (size_t)s->stride + (size_t)x] = o->color;
				}
			}
		}
	}
}

static gvFontOptions *f_font_options_create(void) { return (gvFontOptions *)make(OPTIONS); }
static void f_font_options_destroy(gvFontOptions *o) { drop(o, OPTIONS); }

static gvFace *
f_toy_font_face_create(const char *family, gvSlant slant, gvWeight weight)
{
	Object *o = make(FACE);

	if (family == NULL || (slant != 0 && slant != 1) || (weight != 0 && weight != 1)) {
		wrong("the arguments of a face");
	}
	o->style = (int)slant * 2 + (int)weight;
	return (gvFace *)o;
}

static void f_font_face_destroy(gvFace *f) { drop(f, FACE); }

static gvFont *
f_scaled_font_create(gvFace *face, const gvMatrix *font, const gvMatrix *user, const gvFontOptions *options)
{
	Object *o = make(FONT);

	use(options, OPTIONS);
	if (font->xx != font->yy || font->xy != 0 || user->xx != 1 || user->yy != 1) {
		wrong("the matrices of a font");
	}
	o->style = use(face, FACE)->style;
	o->size = font->xx;
	o->status = outcome();
	return (gvFont *)o;
}

static gvStatus f_scaled_font_status(gvFont *f) { return use(f, FONT)->status; }
static void f_scaled_font_destroy(gvFont *f) { drop(f, FONT); }

static void
f_scaled_font_extents(gvFont *f, gvFontExtents *e)
{
	use(f, FONT);
	*e = (gvFontExtents){ .ascent = 11.5, .descent = 3.25, .height = 15, .max_x_advance = 8, .max_y_advance = 0 };
}

static void
f_scaled_font_glyph_extents(gvFont *f, const gvGlyph *glyphs, int count, gvTextExtents *e)
{
	const Ink ink = inkOf(glyphs->index);

	use(f, FONT);
	if (count != 1) {
		wrong("the extents of several glyphs");
	}
	*e = (gvTextExtents){ .x_bearing = ink.left, .y_bearing = -14, .width = ink.right - ink.left, .height = 19, .x_advance = ink.advance };
}

static gvStatus
f_scaled_font_text_to_glyphs(gvFont *f, double x, double y, const char *utf8, int size, gvGlyph **glyphs, int *count,
	gvTextCluster **clusters, int *clusterCount, gvTextClusterFlags *flags)
{
	const unsigned char *s = (const unsigned char *)utf8;
	const int more = s[0] < 0x80 ? 0 : s[0] < 0xE0 ? 1 : s[0] < 0xF0 ? 2 : 3;
	unsigned long c = more == 0 ? s[0] : s[0] & (0x3Fu >> more);
	Object *o = use(f, FONT);
	int i;

	if (clusters != NULL || clusterCount != NULL || flags != NULL || *glyphs == NULL || *count < 1 || size != more + 1) {
		wrong("the arguments of text_to_glyphs");
	}
	for (i = 1; i <= more; i++) {
		if ((s[i] & 0xC0) != 0x80) {
			wrong("no UTF-8");
		}
		c = c << 6 | (s[i] & 0x3Fu);
	}
	if (c > 0x10FFFF || (c >= 0xD800 && c < 0xE000) || (c >= 0xFDD0 && c <= 0xFDEF) || (c & 0xFFFE) == 0xFFFE) {
		o->status = (gvStatus)INVALID_STRING;
	}
	if (o->status == 0) {
		o->status = outcome();
	}
	if (o->status != 0) {
		return o->status;
	}
	/* (now and then an array of its own, which cairo may also give) */
	if (c % 3 == 0) {
		*glyphs = malloc(sizeof **glyphs);
	}
	(*glyphs)[0] = (gvGlyph){ .index = c < 0x3000 ? c : 0, .x = x, .y = y };
	*count = 1;
	return 0;
}

static void f_glyph_free(gvGlyph *glyphs) { free(glyphs); }


/*** The library ***/

static char library[64];

void *
fakecairo_load(const char *path, size_t size)
{
	char name[sizeof library];

	if (size >= sizeof name) {
		return NULL;
	}
	memcpy(name, path, size);
	name[size] = 0;
	if (strcmp(name, "fake") != 0 && strcmp(name, "old") != 0 && strncmp(name, "without ", 8) != 0) {
		return NULL;
	}
	memcpy(library, name, sizeof library);
	return library;
}

void *
fakecairo_find(void *handle, const char *name)
{
	if (handle != library) {
		wrong("another library");
	}
	if (strncmp(library, "without ", 8) == 0 && strcmp(library + 8, name) == 0) {
		return NULL;
	}
	if (strcmp(library, "old") == 0 && strcmp(name, "cairo_version") == 0) {
		return *(void **)&(int (*[]) (void)){ oldVersion }[0];
	}
#define FIND(type, function, parameters) \
	if (strcmp(name, "cairo_" #function) == 0) { \
		type (*f) parameters = f_##function; \
		return *(void **)&f; \
	}
	GV_CAIRO_FUNCTIONS(FIND)
	wrong("an unknown function");
	return NULL;
}

long
fakecairo_objects(void)
{
	return live[SURFACE] + live[CONTEXT] + live[OPTIONS] + live[FACE] + live[FONT];
}

long
fakecairo_fonts(void)
{
	return live[FONT];
}

int
fakecairo_shown(gvGlyph *glyphs, int max)
{
	const int count = shownCount < max ? shownCount : max;

	memcpy(glyphs, shown, (size_t)count * sizeof *glyphs);
	return count;
}

void
fakecairo_fail(long nth, int status)
{
	failAt = nth;
	failWith = status;
}
