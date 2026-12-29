/* gvTerm.c -- the terminals of the GhosttyPlugin's engine: the only file
 * that includes the headers of libghostty-vt.
 *
 * Why there is a layer: ghostty_render_state_* takes several C calls for
 * each cell, and the image wants a frame in one, written straight into its
 * word arrays.  What the terminal asks for while it is fed (replies to the
 * program, bell, title, a hold of the display) is recorded here, so nothing
 * calls back into the image.
 *
 * Nothing here waits, and the time of a call is bounded: see gvFeed.
 */

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ghostty/vt.h>

#include "gvEngine.h"

#define SLICE 256
#define SLICE_LINES_WORK (1 << 16)	/* line feeds of a slice * cells of the terminal */
#define SLICE_LETTERS_WORK (1 << 15)	/* letters of a slice * the longer side */
#define COLUMNS_132 132			/* a program can switch to them, which gvTerm's columns do not follow */
#define ESC 0x1b
#define GV_DEFAULT_FOREGROUND 0xFFFFFF
#define GV_DEFAULT_BACKGROUND 0x000000
#define SCROLL_MAX (INT64_C(1) << 31)
#define POSITION_MAX 16777216.0		/* 2^24 pixels: exact in a float, and an int in the library */
#define UTF8_MOUSE_MAX 2015		/* the last cell that the mouse format of mode 1005 can say */

/* What the painter, which does not see these headers, reads in the cells */
_Static_assert(GV_ATTR_BOLD == GHOSTTY_STYLE_FLAG_BOLD && GV_ATTR_ITALIC == GHOSTTY_STYLE_FLAG_ITALIC
	&& GV_ATTR_STRIKE == GHOSTTY_STYLE_FLAG_STRIKETHROUGH && GV_ATTR_OVERLINE == GHOSTTY_STYLE_FLAG_OVERLINE,
	"GV_ATTR_*: the bits of GhosttyStyleFlags");
_Static_assert(GV_ATTR_UNDERLINE == GHOSTTY_STYLE_UNDERLINE_MASK, "GV_ATTR_UNDERLINE");
_Static_assert(GHOSTTY_CELL_WIDE_WIDE == GV_WIDE, "GV_WIDE");

struct gvTerm {
	GhosttyTerminal terminal;	/* the first: tests/streamtest.c */
	GhosttyRenderState state;
	GhosttyRenderStateRowIterator rowIterator;
	GhosttyRenderStateRowCells cells;
	GhosttyKeyEncoder keyEncoder;
	GhosttyKeyEvent keyEvent;
	GhosttyMouseEncoder mouseEncoder;
	GhosttyMouseEvent mouseEvent;
	uint8_t *reply;			/* what the terminal wants to send to the program */
	size_t replySize, replyCapacity;
	size_t replyMark;		/* replySize when the present slice began */
	uint32_t sliceReplies;		/* replies since then */
	uint32_t waitingReplies;	/* replies in reply */
	bool sliceLost;			/* no room for one of them: the slice sends none */
	bool insideSequence;		/* the last slice may have ended inside an escape sequence */
	uint8_t parser;			/* where the library's parser is: PARSER_* */
	bool repeating;			/* a part of the repeat that comes next is done */
	uint32_t repeat;		/* the parameter so far of a CSI n b, or what is left of it */
	bool held;
	uint32_t bells, titles;
	uint32_t columns, rows, cellWidth, cellHeight;
	uint32_t foreground, background;	/* the default colours of the last frame */
};

static uint64_t repliesDropped;

GV_API uint64_t
gvRepliesDropped(void)
{
	return repliesDropped;
}

GV_API const char *
gvLibraryVersion(void)
{
	return ghostty_version();
}


/*** What the terminal calls while it works ***/

static void
beginReplies(gvTerm *t)
{
	t->replyMark = t->replySize;
	t->sliceReplies = 0;
	t->sliceLost = false;
}

/* A program that asks and never reads would make this grow without end: over
 * the limit, or without memory, all replies of the slice are dropped, so
 * that none is cut in two. */
static void
onWritePty(GhosttyTerminal terminal, void *data, const uint8_t *bytes, size_t size)
{
	gvTerm *t = data;
	size_t needed = t->replySize + size;

	(void)terminal;
	if (!t->sliceLost && needed <= GV_MAX_REPLY && needed > t->replyCapacity) {
		size_t capacity = t->replyCapacity != 0 ? t->replyCapacity : 256;
		uint8_t *grown;

		while (capacity < needed) {
			capacity *= 2;
		}
		if ((grown = realloc(t->reply, capacity)) != NULL) {
			t->reply = grown;
			t->replyCapacity = capacity;
		}
	}
	if (t->sliceLost || needed > GV_MAX_REPLY || needed > t->replyCapacity) {
		if (!t->sliceLost) {
			t->waitingReplies -= t->sliceReplies;
			repliesDropped += t->sliceReplies;
		}
		repliesDropped++;
		t->sliceLost = true;
		t->replySize = t->replyMark;
		return;
	}
	if (size != 0) {
		memcpy(t->reply + t->replySize, bytes, size);
	}
	t->replySize = needed;
	t->sliceReplies++;
	t->waitingReplies++;
}

static void
onBell(GhosttyTerminal terminal, void *data)
{
	(void)terminal;
	((gvTerm *)data)->bells++;
}

static void
onTitle(GhosttyTerminal terminal, void *data)
{
	(void)terminal;
	((gvTerm *)data)->titles++;
}

static void
onHold(GhosttyTerminal terminal, void *data, bool held)
{
	(void)terminal;
	((gvTerm *)data)->held = held;
}

static bool
onSize(GhosttyTerminal terminal, void *data, GhosttySizeReportSize *out)
{
	gvTerm *t = data;

	(void)terminal;
	out->rows = (uint16_t)t->rows;
	out->columns = (uint16_t)t->columns;
	out->cell_width = t->cellWidth;
	out->cell_height = t->cellHeight;
	return true;
}


/*** Life ***/

static int
checkSize(int64_t columns, int64_t rows, int64_t cellWidth, int64_t cellHeight)
{
	if (columns < 1 || columns > GV_MAX_SIDE || rows < 1 || rows > GV_MAX_SIDE
	    || cellWidth < 1 || cellWidth > GV_MAX_SIDE || cellHeight < 1 || cellHeight > GV_MAX_SIDE) {
		return GV_E_ARGUMENT;
	}
	return columns * rows > GV_MAX_CELLS ? GV_E_LIMIT : 0;
}

GV_API void
gvTermFree(gvTerm *t)
{
	ghostty_mouse_event_free(t->mouseEvent);
	ghostty_mouse_encoder_free(t->mouseEncoder);
	ghostty_key_event_free(t->keyEvent);
	ghostty_key_encoder_free(t->keyEncoder);
	ghostty_render_state_row_cells_free(t->cells);
	ghostty_render_state_row_iterator_free(t->rowIterator);
	ghostty_render_state_free(t->state);
	ghostty_terminal_free(t->terminal);
	free(t->reply);
	free(t);
}

GV_API int
gvTermResize(gvTerm *t, int64_t columns, int64_t rows, int64_t cellWidth, int64_t cellHeight)
{
	int code = checkSize(columns, rows, cellWidth, cellHeight);

	if (code != 0) {
		return code;
	}
	beginReplies(t);	/* (a program can ask for a report of the size: mode 2048) */
	code = ghostty_terminal_resize(t->terminal, (uint16_t)columns, (uint16_t)rows, (uint32_t)cellWidth, (uint32_t)cellHeight);
	if (code == GHOSTTY_SUCCESS) {
		t->columns = (uint32_t)columns;
		t->rows = (uint32_t)rows;
		t->cellWidth = (uint32_t)cellWidth;
		t->cellHeight = (uint32_t)cellHeight;
	}
	return code;
}

static int
setOptions(gvTerm *t, uint64_t scrollbackBytes)
{
	size_t scrollback = scrollbackBytes > SIZE_MAX ? SIZE_MAX : (size_t)scrollbackBytes;
	uint64_t noImages = 0;
	const struct {
		GhosttyTerminalOption option;
		const void *value;
	} options[] = {
		{ GHOSTTY_TERMINAL_OPT_USERDATA, t },
		{ GHOSTTY_TERMINAL_OPT_WRITE_PTY, (const void *)onWritePty },
		{ GHOSTTY_TERMINAL_OPT_BELL, (const void *)onBell },
		{ GHOSTTY_TERMINAL_OPT_TITLE_CHANGED, (const void *)onTitle },
		{ GHOSTTY_TERMINAL_OPT_RENDER_HOLD, (const void *)onHold },
		{ GHOSTTY_TERMINAL_OPT_SIZE, (const void *)onSize },
		{ GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES, &scrollback },
		/* nothing draws them, and the end of one image takes 50 ms */
		{ GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT, &noImages },
	};
	size_t i;

	for (i = 0; i < sizeof options / sizeof options[0]; i++) {
		int code = ghostty_terminal_set(t->terminal, options[i].option, options[i].value);

		if (code != GHOSTTY_SUCCESS) {
			return code;
		}
	}
	/* While one of the two is unset the library neither says what a program does
	 * to them (OSC 10 and 11, reverse video) nor answers one that asks. */
	return gvTermSetColors(t, GV_DEFAULT_FOREGROUND, GV_DEFAULT_BACKGROUND);
}

GV_API int64_t
gvTermNew(int64_t columns, int64_t rows, int64_t cellWidth, int64_t cellHeight, uint64_t scrollbackBytes)
{
	gvTerm *t;
	int code = checkSize(columns, rows, cellWidth, cellHeight);

	if (code != 0 || (code = gvHandleReserve()) != 0) {
		return code;
	}
	if ((t = calloc(1, sizeof *t)) == NULL) {
		return GV_E_NOMEM;
	}
	if ((code = ghostty_terminal_new(NULL, &t->terminal, (uint16_t)columns, (uint16_t)rows)) != GHOSTTY_SUCCESS
	    || (code = ghostty_render_state_new(NULL, &t->state)) != GHOSTTY_SUCCESS
	    || (code = ghostty_render_state_row_iterator_new(NULL, &t->rowIterator)) != GHOSTTY_SUCCESS
	    || (code = ghostty_render_state_row_cells_new(NULL, &t->cells)) != GHOSTTY_SUCCESS
	    || (code = ghostty_key_encoder_new(NULL, &t->keyEncoder)) != GHOSTTY_SUCCESS
	    || (code = ghostty_key_event_new(NULL, &t->keyEvent)) != GHOSTTY_SUCCESS
	    || (code = ghostty_mouse_encoder_new(NULL, &t->mouseEncoder)) != GHOSTTY_SUCCESS
	    || (code = ghostty_mouse_event_new(NULL, &t->mouseEvent)) != GHOSTTY_SUCCESS
	    || (code = gvTermResize(t, columns, rows, cellWidth, cellHeight)) != GHOSTTY_SUCCESS
	    || (code = setOptions(t, scrollbackBytes)) != GHOSTTY_SUCCESS) {
		gvTermFree(t);
		return code == GHOSTTY_OUT_OF_MEMORY ? GV_E_NOMEM : code;
	}
	return gvHandleNew(GV_KIND_TERMINAL, t);
}


/*** What the program writes ***/

static size_t
columnsOf(const gvTerm *t)
{
	return t->columns > COLUMNS_132 ? t->columns : COLUMNS_132;
}

/* How many letters a slice may hold.  In insert mode a letter moves the rest
 * of its row, and between margins two columns apart every second one scrolls
 * all rows; 0.1 ms for one in a terminal of 480 x 135. */
static uint32_t
lettersPerSlice(const gvTerm *t)
{
	const size_t side = columnsOf(t) > t->rows ? columnsOf(t) : t->rows, n = SLICE_LETTERS_WORK / side;

	return n > SLICE ? SLICE : n > 1 ? (uint32_t)n : 1;
}

/* How many of the n bytes a slice may hold for their line feeds.  Between
 * left and right margins a line feed copies the whole region cell by cell:
 * 0.2 ms in a terminal of 480 x 135, and 9 when each cell has a cluster.  So a
 * slice holds 12 of them at 120 x 40, and one in that terminal and in larger
 * ones.  VT and FF do the same and are rare: one ends the slice. */
static size_t
linesOfSlice(const gvTerm *t, const uint8_t *data, size_t n)
{
	size_t lines = SLICE_LINES_WORK / (columnsOf(t) * t->rows);
	const uint8_t *p, *end;

	if ((p = memchr(data, '\v', n)) != NULL) {
		n = (size_t)(p + 1 - data);
	}
	if ((p = memchr(data, '\f', n)) != NULL) {
		n = (size_t)(p + 1 - data);
	}
	for (p = data, end = data + n; (p = memchr(p, '\n', (size_t)(end - p))) != NULL;) {
		p++;
		if (lines-- <= 1) {
			return (size_t)(p - data);
		}
	}
	return n;
}

/* The size of the next slice of data.  Some sequences take milliseconds (a
 * switch between 80 and 132 columns over a full history: 12), and 256 bytes
 * can hold forty of them, so a slice ends before its second ESC: every
 * sequence that is slow starts with one.  When the slice before ended inside
 * a sequence, that one ends here, and the slice stops at the first ESC. */
static size_t
nextSlice(gvTerm *t, const uint8_t *data, size_t size)
{
	size_t n = lettersPerSlice(t), lines;
	const uint8_t *esc, *second;
	bool atEsc = false;

	n = size < n ? size : n;
	esc = memchr(data, ESC, n);
	if (esc != NULL && (!t->insideSequence || esc == data)) {
		second = memchr(esc + 1, ESC, n - (size_t)(esc + 1 - data));
		if (second != NULL) {
			n = (size_t)(second - data);
			atEsc = true;
		}
	} else if (esc != NULL) {
		n = (size_t)(esc - data);
		atEsc = true;
	}
	lines = linesOfSlice(t, data, n);
	if (lines < n) {
		n = lines;
		atEsc = false;
		if (esc != NULL && esc >= data + n) {
			esc = NULL;	/* it is not in the slice */
		}
	}
	/* (without an ESC the slice may still be all inside a long sequence) */
	t->insideSequence = !atEsc && (esc != NULL || t->insideSequence);
	return n;
}

/* One sequence has no bound of its own: CSI n b prints the last character n
 * times, 65535 at most, which takes 60 ms in a terminal of 120 columns with
 * margins and 300 in a wide or a very narrow one.  To print it 256 times and
 * then n - 256 times is the same, so a long repeat is fed in parts, each with
 * the letters of a slice.  For that the engine follows the library's parser
 * (its table is src/terminal/parse_table.zig) as far as it takes to know a
 * CSI n b, and CSI n ; b, from everything else.  A byte 0x9b starts a CSI too,
 * but not in text or in the payload of a string. */
enum {
	PARSER_OTHER,		/* text, or a payload (OSC, DCS), which only ESC, CAN and SUB leave */
	PARSER_ESC,
	PARSER_ESC_MORE,	/* after ESC and an intermediate */
	PARSER_STRING,		/* SOS, PM, APC */
	PARSER_DCS,		/* before its payload */
	PARSER_DCS_PARAMETERS,
	PARSER_DCS_MORE,	/* after an intermediate */
	PARSER_CSI,		/* in the first parameter */
	PARSER_CSI_SECOND,	/* after its semicolon */
	PARSER_CSI_MORE		/* a sequence that is no repeat */
};

#define REPEAT_MAX 65535	/* the library's parameters end there */

static void
parse(gvTerm *t, uint8_t c)
{
	const bool digit = c >= '0' && c <= '9';

	if (c == ESC) {
		t->parser = PARSER_ESC;
		return;
	}
	if (t->parser == PARSER_OTHER || (c < 0x20 && c != 0x18 && c != 0x1a) || c == 0x7f || c >= 0xa0) {
		return;		/* (a control is executed inside a sequence too) */
	}
	if (c < 0x20 || c >= 0x80) {
		t->parser = c == 0x9b ? PARSER_CSI : c == 0x90 ? PARSER_DCS
			: c == 0x98 || c == 0x9e || c == 0x9f ? PARSER_STRING : PARSER_OTHER;
		t->repeat = 0;
		return;
	}
	switch (t->parser) {
	case PARSER_ESC:
		t->parser = c == '[' ? PARSER_CSI : c == 'P' ? PARSER_DCS
			: c == 'X' || c == '^' || c == '_' ? PARSER_STRING : c < 0x30 ? PARSER_ESC_MORE : PARSER_OTHER;
		t->repeat = 0;
		break;
	case PARSER_ESC_MORE:
	case PARSER_DCS_MORE:
		if (c >= 0x30) {
			t->parser = PARSER_OTHER;
		}
		break;
	case PARSER_STRING:
		break;
	case PARSER_DCS:
	case PARSER_DCS_PARAMETERS:
		t->parser = c < 0x30 ? PARSER_DCS_MORE
			: digit || c == ';' || (c >= '<' && c <= '?' && t->parser == PARSER_DCS) ? PARSER_DCS_PARAMETERS : PARSER_OTHER;
		break;
	default:		/* PARSER_CSI... */
		if (c >= 0x40) {
			t->parser = PARSER_OTHER;
		} else if (t->parser == PARSER_CSI && digit) {
			t->repeat = t->repeat * 10 + (c - '0');
			if (t->repeat > REPEAT_MAX) {
				t->repeat = REPEAT_MAX;
			}
		} else {
			t->parser = t->parser == PARSER_CSI && c == ';' ? PARSER_CSI_SECOND : PARSER_CSI_MORE;
		}
	}
}

/* Is c, the next byte, the end of a repeat that is fed in parts? */
static bool
atLongRepeat(const gvTerm *t, uint8_t c)
{
	return c == 'b' && (t->parser == PARSER_CSI || t->parser == PARSER_CSI_SECOND)
		&& (t->repeating || t->repeat > lettersPerSlice(t));
}

/* Feeds one part, and answers whether it was the last.  The ESC of the first
 * one ends the sequence that the library has read up to its b. */
static bool
feedRepeatPart(gvTerm *t)
{
	char part[16];
	uint32_t letters = lettersPerSlice(t), n = t->repeat < letters ? t->repeat : letters;
	int size = snprintf(part, sizeof part, "\033[%ub", (unsigned)n);

	ghostty_terminal_vt_write(t->terminal, (const uint8_t *)part, (size_t)size);
	t->repeat -= n;
	t->repeating = t->repeat != 0;
	if (!t->repeating) {
		t->parser = PARSER_OTHER;
		t->insideSequence = false;
	}
	return !t->repeating;
}

/* Follows the parser over the n bytes of a slice, which ends before a long
 * repeat does; answers its size */
static size_t
parseSlice(gvTerm *t, const uint8_t *data, size_t n)
{
	size_t i = 0;

	if (t->repeating) {	/* the rest of the repeat was not fed: forget it */
		t->repeating = false;
		t->parser = PARSER_OTHER;
	}
	while (i < n) {
		if (t->parser == PARSER_OTHER) {
			const uint8_t *esc = memchr(data + i, ESC, n - i);

			if (esc == NULL) {
				return n;
			}
			i = (size_t)(esc - data);
		} else if (atLongRepeat(t, data[i])) {
			return i;
		}
		parse(t, data[i++]);
	}
	return n;
}

GV_API size_t
gvFeed(gvTerm *t, const uint8_t *data, size_t size, int64_t deadline)
{
	size_t fed = 0;

	while (fed < size) {
		beginReplies(t);
		if (atLongRepeat(t, data[fed])) {
			fed += feedRepeatPart(t);
		} else {
			size_t n = parseSlice(t, data + fed, nextSlice(t, data + fed, size - fed));

			ghostty_terminal_vt_write(t->terminal, data + fed, n);
			fed += n;
		}
		if (gvNow() >= deadline) {
			break;
		}
	}
	return fed;
}

GV_API size_t
gvTermTakeReply(gvTerm *t, uint8_t *out, size_t size)
{
	size_t n = t->replySize < size ? t->replySize : size;

	if (n != 0) {
		memcpy(out, t->reply, n);
		memmove(t->reply, t->reply + n, t->replySize - n);
		t->replySize -= n;
		if (t->replySize == 0) {
			t->waitingReplies = 0;
		}
	}
	return n;
}

GV_API size_t
gvTermReplies(gvTerm *t, const uint8_t **replies)
{
	*replies = t->reply;
	return t->replySize;
}

GV_API void
gvTermForgetReplies(gvTerm *t, int dropped)
{
	if (dropped) {
		repliesDropped += t->waitingReplies;
	}
	t->replySize = 0;
	t->waitingReplies = 0;
}

GV_API int
gvTermIsHeld(gvTerm *t)
{
	return t->held;
}

GV_API size_t
gvTermTitle(gvTerm *t, const uint8_t **title)
{
	GhosttyString s = {0};

	if (ghostty_terminal_get(t->terminal, GHOSTTY_TERMINAL_DATA_TITLE, &s) != GHOSTTY_SUCCESS) {
		return 0;
	}
	*title = s.ptr;
	return s.len;
}


/*** Frames ***/

static uint32_t
rgb(GhosttyColorRgb c)
{
	return (uint32_t)c.r << 16 | (uint32_t)c.g << 8 | c.b;
}

static GhosttyColorRgb
colorOf(uint32_t v)
{
	return (GhosttyColorRgb){ .r = (uint8_t)(v >> 16), .g = (uint8_t)(v >> 8), .b = (uint8_t)v };
}

static uint32_t
halfway(uint32_t a, uint32_t b)
{
	return ((a & 0xFEFEFE) >> 1) + ((b & 0xFEFEFE) >> 1);
}

GV_API int
gvTermSetColors(gvTerm *t, uint32_t foreground, uint32_t background)
{
	GhosttyColorRgb f = colorOf(foreground), b = colorOf(background);
	int code = ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND, &f);

	return code != 0 ? code : ghostty_terminal_set(t->terminal, GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND, &b);
}

/* The header of a frame, but its counts */
static int
fillHeader(gvTerm *t, uint32_t *header)
{
	GhosttyRenderStateColors colors = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
	GhosttyRenderStateCursor cursor = GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);
	GhosttyTerminalScreen screen = GHOSTTY_TERMINAL_SCREEN_PRIMARY;
	GhosttyTerminalScrollbar bar = {0};
	bool mouse = false;
	int code;

	if ((code = ghostty_render_state_get(t->state, GHOSTTY_RENDER_STATE_DATA_COLORS, &colors)) != 0
	    || (code = ghostty_render_state_get(t->state, GHOSTTY_RENDER_STATE_DATA_CURSOR, &cursor)) != 0) {
		return code;
	}
	header[GV_H_FOREGROUND] = rgb(colors.foreground);
	header[GV_H_BACKGROUND] = rgb(colors.background);
	header[GV_H_CURSOR_COLOR] = colors.cursor_has_value ? rgb(colors.cursor) : GV_NO_COLOR;
	header[GV_H_CURSOR_VISIBLE] = cursor.visible && cursor.viewport_has_value;
	if (cursor.viewport_has_value) {
		header[GV_H_CURSOR_X] = cursor.viewport_x;
		header[GV_H_CURSOR_Y] = cursor.viewport_y;
		header[GV_H_CURSOR_WIDE_TAIL] = cursor.wide_tail;
	}
	header[GV_H_CURSOR_STYLE] = (uint32_t)cursor.visual_style;
	header[GV_H_CURSOR_BLINKING] = cursor.blinking;
	header[GV_H_BELLS] = t->bells;
	header[GV_H_TITLES] = t->titles;
	ghostty_terminal_get(t->terminal, GHOSTTY_TERMINAL_DATA_ACTIVE_SCREEN, &screen);
	header[GV_H_ALTERNATE] = screen == GHOSTTY_TERMINAL_SCREEN_ALTERNATE;
	ghostty_terminal_get(t->terminal, GHOSTTY_TERMINAL_DATA_MOUSE_TRACKING, &mouse);
	header[GV_H_MOUSE] = mouse;
	ghostty_terminal_get(t->terminal, GHOSTTY_TERMINAL_DATA_SCROLLBAR, &bar);
	header[GV_H_SCROLL_TOTAL] = (uint32_t)bar.total;
	header[GV_H_SCROLL_OFFSET] = (uint32_t)bar.offset;
	header[GV_H_SCROLL_LENGTH] = (uint32_t)bar.len;
	return 0;
}

/* The cell at the iterator's place into out[0 .. 3], as it is to be shown:
 * inverse, faint and invisible are already in the colours */
static void
fillCell(gvTerm *t, uint32_t foreground, uint32_t background, uint32_t *out)
{
	GhosttyCell raw = 0;
	GhosttyCellWide wide = GHOSTTY_CELL_WIDE_NARROW;
	GhosttyColorRgb color;
	uint32_t codePoint = 0, attributes = 0;
	bool flag = false;

	ghostty_render_state_row_cells_get(t->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW, &raw);
	ghostty_cell_get(raw, GHOSTTY_CELL_DATA_CODEPOINT, &codePoint);
	ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &wide);
	attributes = (uint32_t)wide << GV_ATTR_WIDE_SHIFT;
	if (ghostty_render_state_row_cells_get(t->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR, &color) == GHOSTTY_SUCCESS) {
		background = rgb(color);
		attributes |= GV_ATTR_OWN_BACKGROUND;
	}
	ghostty_render_state_row_cells_get(t->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_HAS_STYLING, &flag);
	if (flag) {
		GhosttyStyle style;

		if (ghostty_render_state_row_cells_get(t->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR, &color) == GHOSTTY_SUCCESS) {
			foreground = rgb(color);
		}
		if (ghostty_render_state_row_cells_get(t->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style) == GHOSTTY_SUCCESS) {
			attributes |= style.flags;
			if (style.flags & GHOSTTY_STYLE_FLAG_INVERSE) {
				uint32_t swapped = foreground;

				foreground = background;
				background = swapped;
				attributes |= GV_ATTR_OWN_BACKGROUND;
			}
			if (style.flags & GHOSTTY_STYLE_FLAG_FAINT) {
				foreground = halfway(foreground, background);
			}
			if (style.flags & GHOSTTY_STYLE_FLAG_INVISIBLE) {
				foreground = background;
			}
		}
	}
	flag = false;
	ghostty_render_state_row_cells_get(t->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_SELECTED, &flag);
	if (flag) {
		attributes |= GV_ATTR_SELECTED;
	}
	out[0] = codePoint;
	out[1] = foreground;
	out[2] = background;
	out[3] = attributes;
}

/* The record of a cell of several code points at pool + used: its size, or 0
 * when the cell is not one, or the pool is full */
static size_t
fillCluster(gvTerm *t, uint32_t cell, uint8_t *pool, size_t used, size_t size)
{
	uint32_t length = 0, record[2];
	GhosttyBuffer text;
	size_t n;

	ghostty_render_state_row_cells_get(t->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_LEN, &length);
	if (length < 2 || size - used < sizeof record) {
		return 0;
	}
	text = (GhosttyBuffer){ .ptr = pool + used + sizeof record, .cap = size - used - sizeof record };
	if (ghostty_render_state_row_cells_get(t->cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8, &text) != GHOSTTY_SUCCESS) {
		return 0;
	}
	record[0] = cell;
	record[1] = (uint32_t)text.len;
	memcpy(pool + used, record, sizeof record);
	n = sizeof record + ((text.len + 3) & ~(size_t)3);
	return n < size - used ? n : size - used;
}

/* The iterator to the next row that changed, or to the next one of all; *y is
 * its number, and UINT16_MAX before the first */
static bool
nextRow(gvTerm *t, bool all, uint16_t *y)
{
	if (!all) {
		return ghostty_render_state_row_iterator_next_dirty(t->rowIterator, y);
	}
	++*y;
	return ghostty_render_state_row_iterator_next(t->rowIterator);
}

GV_API int
gvTermFrame(gvTerm *t, uint32_t header[GV_HEADER_WORDS], uint32_t *grid, size_t gridWords,
	uint32_t *dirtyRows, size_t dirtyWords, uint8_t *clusters, size_t clusterSize)
{
	const uint32_t columns = t->columns, rows = t->rows;
	uint32_t dirty = 0, foreground, background;
	size_t pool = 0;
	uint16_t y = UINT16_MAX;
	bool all;
	int code;

	memset(header, 0, GV_HEADER_WORDS * sizeof *header);
	header[GV_H_COLUMNS] = columns;
	header[GV_H_ROWS] = rows;
	if ((size_t)columns * rows * GV_CELL_WORDS > gridWords || dirtyWords < rows) {
		return GHOSTTY_OUT_OF_SPACE;
	}
	if ((code = ghostty_render_state_update(t->state, t->terminal)) != 0
	    || (code = fillHeader(t, header)) != 0
	    || (code = ghostty_render_state_get(t->state, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &t->rowIterator)) != 0) {
		return code;
	}
	foreground = header[GV_H_FOREGROUND];
	background = header[GV_H_BACKGROUND];
	/* the cells hold these two, and the library marks no row when they change */
	all = foreground != t->foreground || background != t->background;
	while (dirty < rows && nextRow(t, all, &y)) {
		uint32_t *out, x;

		if (y >= rows) {
			continue;
		}
		out = grid + (size_t)y * columns * GV_CELL_WORDS;
		if ((code = ghostty_render_state_row_get(t->rowIterator, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &t->cells)) != 0) {
			return code;
		}
		dirtyRows[dirty++] = y;
		for (x = 0; x < columns && ghostty_render_state_row_cells_next(t->cells); x++, out += GV_CELL_WORDS) {
			fillCell(t, foreground, background, out);
			if (out[0] != 0) {
				size_t n = fillCluster(t, y * columns + x, clusters, pool, clusterSize);

				if (n != 0) {
					pool += n;
					out[3] |= GV_ATTR_CLUSTER;
				}
			}
		}
		for (; x < columns; x++, out += GV_CELL_WORDS) {
			out[0] = 0;
			out[1] = foreground;
			out[2] = background;
			out[3] = 0;
		}
	}
	header[GV_H_DIRTY] = dirty;
	header[GV_H_CLUSTER_BYTES] = (uint32_t)pool;
	if ((code = ghostty_render_state_clean(t->state)) != 0) {
		return code;
	}
	t->foreground = foreground;
	t->background = background;
	return (int)dirty;
}


/*** What the user does ***/

GV_API int64_t
gvTermKey(gvTerm *t, int action, int key, uint32_t modifiers, uint32_t consumed,
	const uint8_t *text, size_t textSize, uint32_t unshifted, uint8_t *out, size_t size)
{
	GhosttyString s = { .ptr = text, .len = textSize };
	const GhosttyOptionAsAlt alt = GHOSTTY_OPTION_AS_ALT_TRUE;
	size_t n = 0;
	int code;

	if (ghostty_key_event_set_action(t->keyEvent, (GhosttyKeyAction)action) != GHOSTTY_SUCCESS
	    || ghostty_key_event_set_key(t->keyEvent, (GhosttyKey)key) != GHOSTTY_SUCCESS) {
		return GV_E_ARGUMENT;
	}
	ghostty_key_encoder_set_from_terminal(t->keyEncoder, t->terminal);
	/* (macOS only: the image has decided already whether the key composes a character) */
	ghostty_key_encoder_set(t->keyEncoder, GHOSTTY_KEY_ENCODER_OPT_MACOS_OPTION_AS_ALT, &alt);
	ghostty_key_event_set_mods(t->keyEvent, (GhosttyMods)modifiers);
	ghostty_key_event_set_consumed_mods(t->keyEvent, (GhosttyMods)consumed);
	ghostty_key_event_set_utf8(t->keyEvent, s);
	ghostty_key_event_set_unshifted_codepoint(t->keyEvent, unshifted);
	code = ghostty_key_encoder_encode(t->keyEncoder, t->keyEvent, out, size, &n);
	/* the event borrows the text, an object of the image: drop it */
	ghostty_key_event_set_utf8(t->keyEvent, (GhosttyString){0});
	return code != 0 ? code : (int64_t)n;
}

static bool
modeIsSet(gvTerm *t, GhosttyMode mode)
{
	GhosttyTerminalModeConfig config = { .mode = mode };

	return ghostty_terminal_get(t->terminal, GHOSTTY_TERMINAL_DATA_MODE, &config) == GHOSTTY_SUCCESS && config.value;
}

GV_API int64_t
gvTermMouse(gvTerm *t, int action, int button, uint32_t modifiers, int anyPressed,
	double x, double y, uint8_t *out, size_t size)
{
	GhosttyMouseEncoderSize screen = {
		.size = sizeof screen,
		.screen_width = t->columns * t->cellWidth, .screen_height = t->rows * t->cellHeight,
		.cell_width = t->cellWidth, .cell_height = t->cellHeight
	};
	bool pressed = anyPressed != 0, trackLast = true;
	size_t n = 0;
	int code;

	/* (the comparisons are false for a NaN) */
	if (!(fabs(x) <= POSITION_MAX) || !(fabs(y) <= POSITION_MAX)
	    || ghostty_mouse_event_set_action(t->mouseEvent, (GhosttyMouseAction)action) != GHOSTTY_SUCCESS) {
		return GV_E_ARGUMENT;
	}
	if (button == 0) {
		ghostty_mouse_event_clear_button(t->mouseEvent);
	} else if (ghostty_mouse_event_set_button(t->mouseEvent, (GhosttyMouseButton)button) != GHOSTTY_SUCCESS) {
		return GV_E_ARGUMENT;
	}
	/* the library writes the cell as one character, without a limit */
	if ((x / t->cellWidth >= UTF8_MOUSE_MAX || y / t->cellHeight >= UTF8_MOUSE_MAX) && modeIsSet(t, GHOSTTY_MODE_MOUSE_FORMAT_UTF8)) {
		return 0;
	}
	ghostty_mouse_encoder_set_from_terminal(t->mouseEncoder, t->terminal);
	ghostty_mouse_encoder_set(t->mouseEncoder, GHOSTTY_MOUSE_ENCODER_OPT_SIZE, &screen);
	ghostty_mouse_encoder_set(t->mouseEncoder, GHOSTTY_MOUSE_ENCODER_OPT_ANY_BUTTON_PRESSED, &pressed);
	ghostty_mouse_encoder_set(t->mouseEncoder, GHOSTTY_MOUSE_ENCODER_OPT_TRACK_LAST_CELL, &trackLast);
	ghostty_mouse_event_set_mods(t->mouseEvent, (GhosttyMods)modifiers);
	ghostty_mouse_event_set_position(t->mouseEvent, (GhosttyMousePosition){ .x = (float)x, .y = (float)y });
	code = ghostty_mouse_encoder_encode(t->mouseEncoder, t->mouseEvent, out, size, &n);
	return code != 0 ? code : (int64_t)n;
}

GV_API int64_t
gvTermPaste(gvTerm *t, const uint8_t *text, size_t textSize, uint8_t *out, size_t size)
{
	size_t n = 0;
	char *copy = malloc(textSize != 0 ? textSize : 1);	/* the encoder writes into its input */
	int code;

	if (copy == NULL) {
		return GV_E_NOMEM;
	}
	if (textSize != 0) {
		memcpy(copy, text, textSize);
	}
	code = ghostty_paste_encode(copy, textSize, modeIsSet(t, GHOSTTY_MODE_BRACKETED_PASTE), out, size, &n);
	free(copy);
	return code != 0 ? code : (int64_t)n;
}

GV_API int64_t
gvTermFocus(gvTerm *t, int gained, uint8_t *out, size_t size)
{
	size_t n = 0;
	int code;

	if (!modeIsSet(t, GHOSTTY_MODE_FOCUS_EVENT)) {
		return 0;
	}
	code = ghostty_focus_encode(gained ? GHOSTTY_FOCUS_GAINED : GHOSTTY_FOCUS_LOST, out, size, &n);
	return code != 0 ? code : (int64_t)n;
}

GV_API int
gvTermScroll(gvTerm *t, int64_t rows)
{
	GhosttyTerminalScrollViewport s = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA };

	s.value.delta = (intptr_t)(rows > SCROLL_MAX ? SCROLL_MAX : rows < -SCROLL_MAX ? -SCROLL_MAX : rows);
	return ghostty_terminal_scroll_viewport(t->terminal, s);
}

GV_API int
gvTermScrollToBottom(gvTerm *t)
{
	GhosttyTerminalScrollViewport s = { .tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM };

	return ghostty_terminal_scroll_viewport(t->terminal, s);
}

GV_API int
gvColumns(uint32_t codePoint)
{
	return ghostty_unicode_codepoint_width(codePoint);
}
