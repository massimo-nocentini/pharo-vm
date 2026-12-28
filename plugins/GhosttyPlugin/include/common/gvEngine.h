/* gvEngine.h -- the engine of the GhosttyPlugin: terminals (libghostty-vt
 * 1.1.0), pseudo-terminals with their programs, and painters (cairo), behind
 * handles.  It knows nothing of the VM: the glue (src/common/GhosttyPlugin.c)
 * checks the arguments of the primitives and passes pointers for the time of
 * one call, and tests/enginetest.c, tests/ptytest.c and tests/painttest.c run
 * the engine without a VM.  Every function is called on the VM thread.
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
#define GV_MAX_CELLS (1 << 17)		/* columns * rows: a window of a 5K screen has 640 x 180 */
#define GV_MAX_PTYS 256
#define GV_MAX_QUEUE (64 << 20)		/* bytes for one program, GV_MAX_REPLY of them for the terminal's replies */
#define GV_MAX_REPLY (64 << 10)		/* of the terminal's own replies, waiting */
#define GV_MAX_PAINTERS 64

/* The microseconds of one call of primitiveTerminalFeed */
#define GV_FEED_BUDGET 3000

/* The microseconds that a pump may be given */
#define GV_MIN_BUDGET 100
#define GV_MAX_BUDGET 100000

/* Misuse and exhaustion, which the glue turns into failures; the results of
 * libghostty-vt (GhosttyResult, -1 to -10) are answers. */
enum {
	GV_E_KIND = -1000,	/* no handle, or of another kind */
	GV_E_NOTFOUND = -1001,	/* released, or of another load or session */
	GV_E_ARGUMENT = -1002,
	GV_E_LIMIT = -1003,
	GV_E_NOMEM = -1004,
	GV_E_CLOSED = -1005,	/* a pseudo-terminal after gvPtyClose */
	GV_E_UNSUPPORTED = -1006,	/* no cairo, or too old a one */
	GV_E_INDEX = -1007
};


/*** The engine and its handles (gvTable.c) ***/

enum { GV_KIND_TERMINAL = 1, GV_KIND_PTY = 2, GV_KIND_PAINTER = 3, GV_KINDS = 4 };

enum { GV_READ = 1, GV_WRITE = 2 };

/* What the engine takes from the VM.  Its aio (docs/PluginServices.md) calls
 * gvReady once for a descriptor that was armed and is ready; what is armed
 * adds up.  On macOS arm and disable may call it for other descriptors before
 * they return, so the engine's state is right before every call of these. */
typedef struct {
	uint64_t seed;		/* of the handles: differs between loads and sessions */
	void (*signal)(int64_t semaphore);
	void (*enable)(int fd, void *data);
	void (*arm)(int fd, int directions);
	void (*disable)(int fd);
	/* a shared library by its name of size bytes, or NULL; it stays loaded */
	void *(*load)(const char *path, size_t size);
	void *(*find)(void *library, const char *name);
} gvHost;

GV_API void gvEngineInit(const gvHost *host);
GV_API const gvHost *gvTheHost(void);

/* Releases everything and forgets the programs that still run: nothing is
 * known to aio afterwards.  Answers 0, and does nothing, where the code has to
 * stay loaded: the C library would go on calling the handler of fork(). */
GV_API int gvEngineShutdown(void);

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
#define GV_ATTR_BOLD (1u << 0)
#define GV_ATTR_ITALIC (1u << 1)
#define GV_ATTR_STRIKE (1u << 6)
#define GV_ATTR_OVERLINE (1u << 7)
#define GV_ATTR_UNDERLINE (7u << 8)	/* not 0: one of its styles */
#define GV_ATTR_WIDE_SHIFT 16
#define GV_WIDE 1			/* there: the cell and the next one are a wide character */
#define GV_ATTR_SELECTED (1u << 18)
#define GV_ATTR_OWN_BACKGROUND (1u << 19)
#define GV_ATTR_CLUSTER (1u << 20)	/* the whole text is in the clusters */
#define GV_NO_COLOR 0xFFFFFFFFu

/* The code points of a cell, at most: libghostty-vt is patched for this */
#define GV_MAX_CLUSTER 17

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

/* The same without a copy, for the pump: the replies that wait, valid until
 * the terminal is used again, and their end, sent or dropped (and counted) */
GV_API size_t gvTermReplies(gvTerm *t, const uint8_t **replies);
GV_API void gvTermForgetReplies(gvTerm *t, int dropped);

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

/* The columns that a terminal gives to a code point alone: 0 (a mark), 1 or 2 */
GV_API int gvColumns(uint32_t codePoint);


/*** Pseudo-terminals and their programs (gvPty.c, gvSpawn.c) ***/

/* A program to start.  The strings are UTF-8; path and directory hold no 0,
 * arguments (the first one is argument 0) and environment are strings that
 * each end with a 0.  A relative path starts at directory. */
typedef struct {
	const uint8_t *path, *arguments, *environment, *directory;
	size_t pathSize, argumentsSize, environmentSize, directorySize;
	int columns, rows, pixelWidth, pixelHeight;
} gvProgram;

/* Where a start failed */
enum { GV_STAGE_PTY = 1, GV_STAGE_DIRECTORY = 2, GV_STAGE_PROGRAM = 3 };

/* Starts it on a new pseudo-terminal, as the leader of a session, with the
 * default signals and no other descriptor: 0, the stage and the errno as
 * -(stage << 16 | errno), or GV_E_NOMEM.  It returns when the program runs.
 * The master does not block. */
GV_API int gvSpawn(const gvProgram *program, int *master, int *pid);

/* A descriptor that becomes readable when the child ends, or -1 */
GV_API int gvExitDescriptor(int pid);

/* Sends a signal to a child that is not reaped, through that descriptor if
 * there is one: 0 or -errno */
GV_API int gvSendSignal(int pid, int exitDescriptor, int number);

GV_API int gvSetSize(int fd, int columns, int rows, int pixelWidth, int pixelHeight);

/* Drops what the kernel holds for the program and from it */
GV_API void gvForgetTraffic(int master);

typedef struct gvPty gvPty;

/* A handle, what gvSpawn answers for a failure, GV_E_LIMIT or GV_E_NOMEM.
 * semaphore is signalled when there is something to pump, and when the program
 * has ended; it may be signalled more often. */
GV_API int64_t gvPtySpawn(const gvProgram *program, int64_t semaphore);

/* Closes it and forgets the semaphore; a program that still runs is reaped
 * when it ends */
GV_API void gvPtyFree(gvPty *p);

/* What the next look at a pseudo-terminal has to wait for (the numbers of
 * docs/BatchedCursors.md) */
enum {
	GV_PUMP_END = 0,	/* the program has ended, and all it wrote was fed */
	GV_PUMP_MORE = 1,	/* the time is over: call again */
	GV_PUMP_RETRY = 2,	/* no event may tell: call again in 100 ms, or at a signal */
	GV_PUMP_WAIT = 3	/* the semaphore will be signalled */
};

/* The whole traffic of a program, for budget microseconds and one slice at
 * most: writes the input that waits, feeds what the program wrote to t, and
 * sends it the replies of t.  Answers bytes fed << 2 | GV_PUMP_*, or
 * GV_E_CLOSED.  The bytes can be 0 with GV_PUMP_MORE (see gvFeed). */
GV_API int64_t gvPtyPump(gvPty *p, gvTerm *t, int64_t budget);

/* Queues the bytes and writes what the kernel takes now, 64 KB at most;
 * answers how many wait, or GV_E_CLOSED, GV_E_LIMIT or GV_E_NOMEM with nothing
 * queued.  The rest goes out by itself while the image pumps.  A Ctrl-C, or
 * another character that the program's terminal turns into a signal, drops all
 * input before it, as in the kernel, but here also when nobody reads it. */
GV_API int64_t gvPtyWrite(gvPty *p, const uint8_t *data, size_t size);

/* 0, -errno or GV_E_CLOSED */
GV_API int gvPtyResize(gvPty *p, int columns, int rows, int pixelWidth, int pixelHeight);

/* 0 or -errno: -ESRCH when the program has ended */
GV_API int gvPtySignal(gvPty *p, int number);

/* GV_RUNNING, the exit status (0 to 255), 256 + the signal that ended it, or
 * -1: ended, and somebody else has taken the status */
#define GV_RUNNING (-2)
GV_API int gvPtyStatus(gvPty *p);

/* Closes the master side, which hangs up the program */
GV_API void gvPtyClose(gvPty *p);

GV_API int gvPtyPid(const gvPty *p);

/* How many programs are not reaped, those of released handles included */
GV_API uint32_t gvChildren(void);

/* For the engine: the semaphores of all are forgotten; the released programs
 * are forgotten */
GV_API void gvPtyMuteAll(void);
GV_API void gvPtyForgetReleased(void);

/* What aio calls: fd, which was armed, is ready */
GV_API void gvReady(int fd, void *data);


/*** Painters (gvCairo.c, gvPaint.c) ***/

/* Looks up what the painters need in the cairo at path, for the painters made
 * from now on: its version (11806 is 1.18.6), GV_E_NOTFOUND (the library, or a
 * function), or GV_E_UNSUPPORTED (before 1.16).  A failure leaves the last
 * success as it is. */
GV_API int gvCairoBind(const char *path, size_t size);

typedef struct gvPainter gvPainter;

/* The font sizes that are taken, in pixels */
#define GV_MIN_FONT 1.0
#define GV_MAX_FONT 1000.0

/* For the font of that name (UTF-8) as cairo's toy text finds it, in four
 * styles.  metrics: the width and height of a cell, and where the base line
 * is.  A handle, a cairo_status_t as a negative number, GV_E_ARGUMENT,
 * GV_E_UNSUPPORTED (nothing is bound), GV_E_LIMIT or GV_E_NOMEM. */
GV_API int64_t gvPainterNew(const uint8_t *family, size_t size, double fontSize, uint32_t metrics[3]);
GV_API void gvPainterFree(gvPainter *p);

enum { GV_CURSOR_NONE = 0, GV_CURSOR_BAR, GV_CURSOR_BLOCK, GV_CURSOR_UNDERLINE, GV_CURSOR_HOLLOW };

/* What there is to paint: count rows of a frame's grid (columns * rows cells),
 * in any order; the records of their clusters as gvTermFrame writes them,
 * where records of other cells are passed over, and a cell without one shows
 * its first code point; the cursor: column, row, GV_CURSOR_*, colour. */
typedef struct {
	const uint32_t *grid, *dirtyRows, *cursor;
	const uint8_t *clusters;
	size_t count, clusterBytes;
	int columns, rows;
} gvPicture;

/* Paints those rows, whole, with the cursor if it is in one of them, into the
 * width * height pixels, which hold the grid from the top left corner on;
 * nothing outside them is written.  Everything is checked before a pixel is
 * written: GV_E_ARGUMENT (the grid does not fit, a cursor that is none),
 * GV_E_INDEX (a row, the cursor's place, a record of a cluster), GV_E_NOMEM.
 * Then 0, or a cairo_status_t as a negative number. */
GV_API int gvPainterPaint(gvPainter *p, uint32_t *pixels, int width, int height, const gvPicture *picture);

#endif /* GV_ENGINE_H */
