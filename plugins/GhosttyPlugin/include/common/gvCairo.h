/* gvCairo.h -- the cairo that the painter (src/engine/gvPaint.c) calls: its
 * types, the X-macro list of its functions, and the table of them, which
 * src/engine/gvCairo.c fills.  The technique is that of the CairoPlugin
 * (cpCairo.h).
 *
 * The plugin never links cairo: the image names the library that its own FFI
 * uses, and the functions are looked up there.  So no header of cairo is
 * needed, and the declarations below are the plugin's own.  With GV_CAIRO_H,
 * where the build has cairo's headers, the types are cairo's and gvCairo.c
 * compares each prototype with cairo's at compile time (cmake/plugins.cmake;
 * tests/run-c-tests.sh --cairo-include). */

#ifndef GV_CAIRO_TYPES_H
#define GV_CAIRO_TYPES_H

#include "gvEngine.h"

#ifdef GV_CAIRO_H

# include <cairo.h>
typedef cairo_t gvContext;
typedef cairo_surface_t gvSurface;
typedef cairo_font_face_t gvFace;
typedef cairo_scaled_font_t gvFont;
typedef cairo_font_options_t gvFontOptions;
typedef cairo_text_cluster_t gvTextCluster;
typedef cairo_matrix_t gvMatrix;
typedef cairo_glyph_t gvGlyph;
typedef cairo_text_extents_t gvTextExtents;
typedef cairo_font_extents_t gvFontExtents;
typedef cairo_status_t gvStatus;
typedef cairo_format_t gvFormat;
typedef cairo_font_slant_t gvSlant;
typedef cairo_font_weight_t gvWeight;
typedef cairo_text_cluster_flags_t gvTextClusterFlags;

#else

/* the struct tags of cairo.h, and the layouts of its value structs */
typedef struct _cairo gvContext;
typedef struct _cairo_surface gvSurface;
typedef struct _cairo_font_face gvFace;
typedef struct _cairo_scaled_font gvFont;
typedef struct _cairo_font_options gvFontOptions;
typedef struct gvTextCluster gvTextCluster;	/* only NULL is passed */
typedef struct { double xx, yx, xy, yy, x0, y0; } gvMatrix;
typedef struct { unsigned long index; double x, y; } gvGlyph;
typedef struct { double x_bearing, y_bearing, width, height, x_advance, y_advance; } gvTextExtents;
typedef struct { double ascent, descent, height, max_x_advance, max_y_advance; } gvFontExtents;
typedef int gvStatus, gvFormat, gvSlant, gvWeight, gvTextClusterFlags;

#endif

#define GV_CAIRO_NO_MEMORY ((gvStatus)1)	/* CAIRO_STATUS_NO_MEMORY */
#define GV_CAIRO_ARGB32 ((gvFormat)0)		/* CAIRO_FORMAT_ARGB32 */

/* The oldest cairo accepted, 1.16.0: older ones were not tried */
#define GV_CAIRO_OLDEST 11600

/* X(return type, name without cairo_, parameters) */
#define GV_CAIRO_FUNCTIONS(X) \
	X(int, version, (void)) \
	X(gvSurface *, image_surface_create, (gvFormat format, int width, int height)) \
	X(gvSurface *, image_surface_create_for_data, (unsigned char *data, gvFormat format, int width, int height, int stride)) \
	X(gvStatus, surface_status, (gvSurface *surface)) \
	X(void, surface_get_font_options, (gvSurface *surface, gvFontOptions *options)) \
	X(void, surface_flush, (gvSurface *surface)) \
	X(void, surface_mark_dirty_rectangle, (gvSurface *surface, int x, int y, int width, int height)) \
	X(void, surface_finish, (gvSurface *surface)) \
	X(void, surface_destroy, (gvSurface *surface)) \
	X(gvContext *, create, (gvSurface *target)) \
	X(gvStatus, status, (gvContext *cr)) \
	X(void, destroy, (gvContext *cr)) \
	X(void, set_source_rgb, (gvContext *cr, double red, double green, double blue)) \
	X(void, set_scaled_font, (gvContext *cr, const gvFont *font)) \
	X(void, show_glyphs, (gvContext *cr, const gvGlyph *glyphs, int count)) \
	X(gvFontOptions *, font_options_create, (void)) \
	X(void, font_options_destroy, (gvFontOptions *options)) \
	X(gvFace *, toy_font_face_create, (const char *family, gvSlant slant, gvWeight weight)) \
	X(void, font_face_destroy, (gvFace *face)) \
	X(gvFont *, scaled_font_create, (gvFace *face, const gvMatrix *font, const gvMatrix *user, const gvFontOptions *options)) \
	X(gvStatus, scaled_font_status, (gvFont *font)) \
	X(void, scaled_font_destroy, (gvFont *font)) \
	X(void, scaled_font_extents, (gvFont *font, gvFontExtents *extents)) \
	X(void, scaled_font_glyph_extents, (gvFont *font, const gvGlyph *glyphs, int count, gvTextExtents *extents)) \
	X(gvStatus, scaled_font_text_to_glyphs, (gvFont *font, double x, double y, const char *utf8, int size, \
		gvGlyph **glyphs, int *glyphCount, gvTextCluster **clusters, int *clusterCount, gvTextClusterFlags *flags)) \
	X(void, glyph_free, (gvGlyph *glyphs))

#define GV_X_FIELD(type, name, parameters) type (*name) parameters;
typedef struct { GV_CAIRO_FUNCTIONS(GV_X_FIELD) } gvCairo;
#undef GV_X_FIELD

/* What gvCairoBind found last, or NULL */
GV_API const gvCairo *gvCairoBound(void);

#endif /* GV_CAIRO_TYPES_H */
