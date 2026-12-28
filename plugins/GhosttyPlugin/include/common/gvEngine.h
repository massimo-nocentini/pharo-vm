/* gvEngine.h -- the engine of the GhosttyPlugin: terminals (libghostty-vt
 * 1.1.0) behind handles.  It knows nothing of the VM: the glue
 * (src/common/GhosttyPlugin.c) checks the arguments of the primitives and
 * passes pointers for the time of one call, and tests/enginetest.c runs the
 * engine without a VM.  Every function is called on the VM thread.
 * docs/Ghostty.md.
 *
 * The names start with gv, never with ghostty_: the plugin's link hides
 * those of the library by that prefix on macOS (cmake/plugins.cmake).
 */

#ifndef GV_ENGINE_H
#define GV_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#define GV_API __attribute__((visibility("hidden")))

#define GV_PROTOCOL 1
#define GV_VERSION "1.0.0"

/* The limits (primitiveInfo) */
#define GV_MAX_SIDE 65535		/* columns, rows, and the pixels of a cell */
#define GV_MAX_CELLS (1 << 18)		/* columns * rows: a frame of them takes 50 ms */
#define GV_MAX_PTYS 256
#define GV_MAX_QUEUE (64 << 20)
#define GV_MAX_REPLY (64 << 10)		/* of the terminal's own replies, waiting */
#define GV_MAX_PAINTERS 64

/* The microseconds of one call of primitiveTerminalFeed */
#define GV_FEED_BUDGET 3000

/* Misuse and exhaustion, which the glue turns into failures; the results of
 * libghostty-vt (GhosttyResult, -1 to -10) are answers. */
enum {
	GV_E_KIND = -1000,	/* no handle, or of another kind */
	GV_E_NOTFOUND = -1001,	/* released, or of another load or session */
	GV_E_ARGUMENT = -1002,
	GV_E_LIMIT = -1003,
	GV_E_NOMEM = -1004
};


/*** The engine and its handles (gvTable.c) ***/

enum { GV_KIND_TERMINAL = 1, GV_KIND_PTY = 2, GV_KIND_PAINTER = 3, GV_KINDS = 4 };

/* What the engine takes from the VM */
typedef struct {
	uint64_t seed;		/* of the handles: differs between loads and sessions */
} gvHost;

GV_API void gvEngineInit(const gvHost *host);

/* Microseconds of the monotonic clock */
GV_API int64_t gvNow(void);

/* The text of an errno into buffer, which it also answers */
GV_API const char *gvErrorString(int code, char *buffer, size_t size);

/* Makes room for one more handle: 0, GV_E_NOMEM or GV_E_LIMIT.  gvHandleNew
 * after it cannot fail. */
GV_API int gvHandleReserve(void);
GV_API int64_t gvHandleNew(int kind, void *object);

/* The object of a live handle of kind: 0, GV_E_KIND or GV_E_NOTFOUND */
GV_API int gvFind(int64_t handle, int kind, void **object);

/* How many objects of kind are alive */
GV_API uint32_t gvLive(int kind);

/* Frees the object of a handle of any kind: 0, GV_E_KIND or GV_E_NOTFOUND */
GV_API int gvRelease(int64_t handle);

/* Frees every object and makes every handle stale; answers how many it freed */
GV_API uint32_t gvReleaseAll(void);


/*** Terminals (gvTerm.c) ***/

typedef struct gvTerm gvTerm;

/* The words of a frame's header; the others are 0 (keep in step with
 * GhosttyVTTerminal>>#header of ghostty.st). */
enum {
	GV_H_DIRTY = 0, GV_H_COLUMNS, GV_H_ROWS, GV_H_CURSOR_X, GV_H_CURSOR_Y, GV_H_CURSOR_VISIBLE,
	GV_H_CURSOR_STYLE, GV_H_CURSOR_COLOR, GV_H_FOREGROUND, GV_H_BACKGROUND, GV_H_CLUSTER_BYTES,
	GV_H_ALTERNATE, GV_H_MOUSE, GV_H_BELLS, GV_H_TITLES, GV_H_SCROLL_TOTAL, GV_H_SCROLL_OFFSET,
	GV_H_SCROLL_LENGTH, GV_H_CURSOR_WIDE_TAIL, GV_H_CURSOR_BLINKING,
	GV_HEADER_WORDS = 32
};

/* A cell of the grid: code point, foreground, background (0xRRGGBB),
 * attributes: bits 0-15 GhosttyStyleFlags, 16-17 GhosttyCellWide, and */
enum { GV_CELL_WORDS = 4 };
#define GV_ATTR_WIDE_SHIFT 16
#define GV_ATTR_SELECTED (1u << 18)
#define GV_ATTR_OWN_BACKGROUND (1u << 19)
#define GV_ATTR_CLUSTER (1u << 20)	/* the whole text is in the clusters */
#define GV_NO_COLOR 0xFFFFFFFFu

/* The version of libghostty-vt */
GV_API const char *gvLibraryVersion(void);

/* How many replies of all terminals were dropped (GV_MAX_REPLY, or no memory) */
GV_API uint64_t gvRepliesDropped(void);

/* A handle, a negative GhosttyResult, GV_E_ARGUMENT, GV_E_LIMIT or GV_E_NOMEM */
GV_API int64_t gvTermNew(int64_t columns, int64_t rows, int64_t cellWidth, int64_t cellHeight, uint64_t scrollbackBytes);
GV_API void gvTermFree(gvTerm *t);

/* 0, a GhosttyResult, GV_E_ARGUMENT or GV_E_LIMIT */
GV_API int gvTermResize(gvTerm *t, int64_t columns, int64_t rows, int64_t cellWidth, int64_t cellHeight);

/* The one way in for what a program writes: feeds slices of data until all
 * of it is fed or gvNow() has reached deadline, one slice at least, and
 * answers how many bytes it fed.  A slice holds at most 256 bytes, the end of
 * at most one escape sequence, and fewer letters and line feeds the larger
 * the terminal is, so a call passes its deadline by one sequence or line feed
 * at most; a long CSI n b (repeat) is several slices.  Its b counts as fed
 * with the last of them, so the answer can be 0: feed the same bytes again. */
GV_API size_t gvFeed(gvTerm *t, const uint8_t *data, size_t size, int64_t deadline);

/* Moves up to size bytes of the terminal's replies to out; answers how many */
GV_API size_t gvTermTakeReply(gvTerm *t, uint8_t *out, size_t size);

/* The rows that changed since the last frame, each at its place in grid
 * (GV_CELL_WORDS * columns * rows words), and their numbers, ascending, in
 * dirtyRows (rows words).  A cell of several code points also has a record
 * in clusters: its index in the grid, the size of its text, the text (UTF-8,
 * padded to 4 bytes); without room for it the cell keeps only its first code
 * point.  Answers the number of dirty rows or a GhosttyResult; when grid or
 * dirtyRows is too small, GHOSTTY_OUT_OF_SPACE (-3), with the size in the
 * header and nothing consumed. */
GV_API int gvTermFrame(gvTerm *t, uint32_t header[GV_HEADER_WORDS], uint32_t *grid, size_t gridWords,
	uint32_t *dirtyRows, size_t dirtyWords, uint8_t *clusters, size_t clusterSize);

/* What the program gets for an event of the user: these answer the bytes
 * written to out (0: nothing to send), a GhosttyResult (-3: out is too
 * small), or GV_E_ARGUMENT. */
GV_API int64_t gvTermKey(gvTerm *t, int action, int key, uint32_t modifiers, uint32_t consumed,
	const uint8_t *text, size_t textSize, uint32_t unshifted, uint8_t *out, size_t size);
GV_API int64_t gvTermMouse(gvTerm *t, int action, int button, uint32_t modifiers, int anyPressed,
	double x, double y, uint8_t *out, size_t size);
/* (out needs textSize + 12 bytes; also GV_E_NOMEM) */
GV_API int64_t gvTermPaste(gvTerm *t, const uint8_t *text, size_t textSize, uint8_t *out, size_t size);
GV_API int64_t gvTermFocus(gvTerm *t, int gained, uint8_t *out, size_t size);

/* By rows (negative: into the history), or to the bottom */
GV_API int gvTermScroll(gvTerm *t, int64_t rows);
GV_API int gvTermScrollToBottom(gvTerm *t);

GV_API int gvTermSetColors(gvTerm *t, uint32_t foreground, uint32_t background);

/* The title, UTF-8, valid until the terminal is used again; answers its size */
GV_API size_t gvTermTitle(gvTerm *t, const uint8_t **title);

/* Whether the program asked to hold the display (mode 2026) */
GV_API int gvTermIsHeld(gvTerm *t);

#endif /* GV_ENGINE_H */
