/* fakecairo.h -- a stand-in for cairo, for the tests of the painter that need
 * one that fails, that lacks a function, that is too old, or that counts
 * (painttest.c, gluetest.c; fakecairo.c).
 *
 * Its letters are dotted rectangles that depend on the code point and the
 * style, wider and higher than the cell of 8 x 16 pixels at any size, so that
 * a painter that does not cut them is seen.  It has no glyph for code points
 * from U+3000 on.  The ink of its marks (U+0300 to U+036F, U+0E34) is where
 * real fonts have it, in the ways that fakecairo.c lists.  Like cairo 1.17.4
 * it takes no text with a surrogate or a noncharacter: the font is in error
 * from then on.  It exits with a message when an object is used after
 * its end, or used wrongly, or when the text is no UTF-8. */

#ifndef GV_FAKECAIRO_H
#define GV_FAKECAIRO_H

#include <stddef.h>

#include "gvCairo.h"

#define FAKECAIRO_VERSION 11804

/* What gvHost.load and find do for it.  The libraries are "fake", "old"
 * (version 1.15.14) and "without <name>" (a function that is missing). */
void *fakecairo_load(const char *path, size_t size);
void *fakecairo_find(void *library, const char *name);

/* The surfaces, contexts, options, faces and fonts that live */
long fakecairo_objects(void);
/* Of these, the fonts */
long fakecairo_fonts(void);

/* The glyphs of the last call that showed some; answers how many (up to max) */
int fakecairo_shown(gvGlyph *glyphs, int max);

/* The nth call from now on that can fail (0: the next one) answers status, or
 * leaves its object in it, as cairo does; -1: none */
void fakecairo_fail(long nth, int status);

#endif /* GV_FAKECAIRO_H */
