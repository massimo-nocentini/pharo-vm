/* gvCairo.c -- finds the functions of cairo in the library that the image
 * names (gvCairo.h). */

#include "gvCairo.h"

#ifdef GV_CAIRO_H
/* Each field has the type of cairo's function.  The operands are not
 * evaluated, so nothing refers to cairo. */
# define GV_X_CHECK(type, name, parameters) \
	_Static_assert(__builtin_types_compatible_p(__typeof__(&cairo_##name), type (*) parameters), "cairo_" #name " is declared otherwise");
GV_CAIRO_FUNCTIONS(GV_X_CHECK)
# undef GV_X_CHECK
_Static_assert(GV_CAIRO_NO_MEMORY == CAIRO_STATUS_NO_MEMORY && GV_CAIRO_ARGB32 == CAIRO_FORMAT_ARGB32, "the constants of cairo");
#endif

static gvCairo bound;
static int isBound;

GV_API int
gvCairoBind(const char *path, size_t size)
{
	const gvHost *host = gvTheHost();
	void *library = host->load(path, size);
	gvCairo found;
	int version;

	if (library == NULL) {
		return GV_E_NOTFOUND;
	}
	/* (dlsym's data pointers are functions, as POSIX requires) */
#define GV_X_FIND(type, name, parameters) \
	*(void **)&found.name = host->find(library, "cairo_" #name); \
	if (found.name == NULL) { \
		return GV_E_NOTFOUND; \
	}
	GV_CAIRO_FUNCTIONS(GV_X_FIND)
#undef GV_X_FIND
	if ((version = found.version()) < GV_CAIRO_OLDEST) {
		return GV_E_UNSUPPORTED;
	}
	bound = found;
	isBound = 1;
	return version;
}

GV_API const gvCairo *
gvCairoBound(void)
{
	return isBound ? &bound : NULL;
}
