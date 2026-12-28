/* gluetest.c -- tests of the GhosttyPlugin's glue against a stand-in for the
 * VM (fakevm.h; run-c-tests.sh, lane glue).  Every primitive is described by
 * a valid call and the kind of each argument, and is then called with a
 * wrong count, wrong classes, stale and foreign handles, integers out of
 * range, read-only, shared and too small buffers: each must fail with its
 * code and change nothing.  The bodies of the fake objects have their exact
 * size, so AddressSanitizer sees an access past the end of one. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fakevm.h"
#include "sqPlatformSpecific.h"
#include "pharovm/common/aio.h"
#include "gvEngine.h"
#include "pollhost.h"
#include "fakecairo.h"

#define PRIMITIVES(P) \
	P(Info) P(ErrorString) P(Release) P(ReleaseAll) P(TerminalNew) P(TerminalResize) P(TerminalFeed) \
	P(TerminalTakeReply) P(TerminalFrame) P(TerminalKey) P(TerminalMouse) P(TerminalPaste) P(TerminalFocus) \
	P(TerminalScroll) P(TerminalSetColors) P(TerminalTitle) P(TerminalIsHeld) \
	P(PtySpawn) P(PtyPump) P(PtyWrite) P(PtyResize) P(PtySignal) P(PtyStatus) P(PtyClose) P(PtyPid) \
	P(CairoBind) P(PainterNew) P(PainterPaint)

#define DECLARE(name) sqInt primitive##name(void); extern signed char primitive##name##AccessorDepth;
PRIMITIVES(DECLARE)
sqInt setInterpreter(struct VirtualMachine *vm);
sqInt initialiseModule(void);
sqInt shutdownModule(void);
const char *getModuleName(void);

#define BAD_ARGUMENT PrimErrBadArgument
#define LIMIT_EXCEEDED 15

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
	printf("gluetest.c:%d: ", line);
	va_start(args, format);
	vprintf(format, args);
	va_end(args);
	printf("\n");
}

#define CHECK(c) check(c, __LINE__, "%s", #c)
#define CHECKF(c, ...) check(c, __LINE__, __VA_ARGS__)

static uint64_t randomState = 7;

static uint32_t
below(uint32_t n)
{
	randomState = randomState * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
	return (uint32_t)(randomState >> 33) % n;
}

/*** The VM's aio, over pollhost.h ***/

static aioHandler ready;	/* the plugin has one */

static void
callReady(int fd, void *data)
{
	ready(fd, data, AIO_R);
}

void
aioEnable(sqInt fd, void *data, int flags)
{
	CHECK(flags == AIO_EXT);	/* (what a fork, or unloading another plugin, depends on) */
	pollhost_enable((int)fd, data);
}

void
aioHandle(sqInt fd, aioHandler handler, int mask)
{
	CHECK(mask != 0 && (mask & ~AIO_RW) == 0);
	ready = handler;
	pollhost_arm((int)fd, callReady, ((mask & AIO_R) != 0 ? POLLHOST_READ : 0) | ((mask & AIO_W) != 0 ? POLLHOST_WRITE : 0));
}

void
aioDisable(sqInt fd)
{
	pollhost_disable((int)fd);
}

/* Calls and checks that the protocol of the VM was followed */
static FakeAnswer
call(int line, const char *name, sqInt (*primitive)(void), int nargs, const sqInt *args)
{
	FakeAnswer a = fake_call(primitive, fakeNil, nargs, args);

	check(a.protocolErrors == 0, line, "%s: %s", name, fake_last_error());
	return a;
}

#define CALL(name, n, ...) call(__LINE__, #name, primitive##name, n, (const sqInt[]){ __VA_ARGS__ })

static sqInt I(sqInt v) { return fake_int(v); }
static sqInt bytes(const char *s) { return fake_bytes(fakeByteArray, s, strlen(s)); }
static sqInt newBytes(size_t n) { return fake_new(fakeByteArray, n); }
static sqInt newWords(size_t n) { return fake_new(fakeWordArray, n); }

/* n bytes, which may hold a 0 */
static sqInt block(const char *s, size_t n) { return fake_bytes(fakeByteArray, s, n); }
#define BLOCK(s) block(s, sizeof s - 1)

static int
holds(sqInt oop, sqInt cls, const char *s)
{
	return fake_is_object(oop) && fake_class_of(oop) == cls && fake_size(oop) == strlen(s) && memcmp(fake_body(oop), s, strlen(s)) == 0;
}

static sqInt
newTerminal(void)
{
	FakeAnswer a = CALL(TerminalNew, 5, I(20), I(5), I(8), I(16), I(100000));

	CHECKF(a.code == 0 && fake_is_int(a.value) && fake_int_value(a.value) > 0, "TerminalNew failed with %d", (int)a.code);
	return a.value;
}

/* A program that sleeps, unless script says something else */
static sqInt
newPty(const char *script)
{
	char arguments[300];
	const int n = snprintf(arguments, sizeof arguments, "sh%c-c%c%s", 0, 0, script);
	FakeAnswer a = CALL(PtySpawn, 9, bytes("/bin/sh"), block(arguments, (size_t)n + 1), BLOCK("PATH=/bin:/usr/bin\0"), bytes("/"),
		I(20), I(5), I(160), I(80), I(7));

	CHECKF(a.code == 0 && fake_is_int(a.value) && fake_int_value(a.value) > 0, "PtySpawn failed with %d", (int)a.code);
	return a.value;
}

/* The cairo of these tests is that of fakecairo.h: cells of 8 x 16 */
static sqInt
newPainter(void)
{
	FakeAnswer a = CALL(PainterNew, 3, bytes("Any Mono"), fake_small_float(14), newWords(3));

	CHECKF(a.code == 0 && fake_is_int(a.value) && fake_int_value(a.value) > 0, "PainterNew failed with %d", (int)a.code);
	return a.value;
}


/*** Every argument of every primitive ***/

/* The kinds: t a terminal, p a pseudo-terminal, g a painter, h any handle, z
 * strings that end with a 0, d the name of a file or a font, s the name of a
 * library, a String, i an integer in lo .. hi, n an integer or nil, x an index
 * or a count, o a Boolean, f a Float, b bytes read, B bytes written, w words
 * read, W words written, P pixels written */
typedef struct {
	const char *name;
	sqInt (*primitive)(void);
	const char *kinds;
	sqInt lo[12], hi[12];
} Spec;

static const Spec specs[] = {
	{ "Info", primitiveInfo, "", { 0 }, { 0 } },
	{ "ErrorString", primitiveErrorString, "i", { 0 }, { INT32_MAX } },
	{ "TerminalNew", primitiveTerminalNew, "iiiii", { 1, 1, 1, 1, 0 }, { 65535, 65535, 65535, 65535, ((sqInt)1 << 60) - 1 } },
	{ "TerminalResize", primitiveTerminalResize, "tiiii", { 0, 1, 1, 1, 1 }, { 0, 65535, 65535, 65535, 65535 } },
	{ "TerminalFeed", primitiveTerminalFeed, "tbxx", { 0 }, { 0 } },
	{ "TerminalTakeReply", primitiveTerminalTakeReply, "tB", { 0 }, { 0 } },
	{ "TerminalFrame", primitiveTerminalFrame, "tWWWB", { 0 }, { 0 } },
	{ "TerminalKey", primitiveTerminalKey, "tiiiibiB", { 0, 0, 0, 0, 0, 0, 0 }, { 0, 2, 175, 65535, 65535, 0, 0x10FFFF } },
	{ "TerminalMouse", primitiveTerminalMouse, "tiiioffB", { 0 }, { 0, 2, 11, 65535 } },
	{ "TerminalPaste", primitiveTerminalPaste, "tbB", { 0 }, { 0 } },
	{ "TerminalFocus", primitiveTerminalFocus, "toB", { 0 }, { 0 } },
	{ "TerminalScroll", primitiveTerminalScroll, "tn", { 0 }, { 0 } },
	{ "TerminalSetColors", primitiveTerminalSetColors, "tii", { 0 }, { 0, 0xFFFFFF, 0xFFFFFF } },
	{ "TerminalTitle", primitiveTerminalTitle, "t", { 0 }, { 0 } },
	{ "TerminalIsHeld", primitiveTerminalIsHeld, "t", { 0 }, { 0 } },
	{ "PtySpawn", primitivePtySpawn, "dzzdiiiii", { 0, 0, 0, 0, 1, 1, 0, 0, 1 }, { 0, 0, 0, 0, 65535, 65535, INT32_MAX, INT32_MAX, INT32_MAX } },
	{ "PtyPump", primitivePtyPump, "pti", { 0, 0, 100 }, { 0, 0, 100000 } },
	{ "PtyWrite", primitivePtyWrite, "pbxx", { 0 }, { 0 } },
	{ "PtyResize", primitivePtyResize, "piiii", { 0, 1, 1, 0, 0 }, { 0, 65535, 65535, INT32_MAX, INT32_MAX } },
	{ "PtySignal", primitivePtySignal, "pi", { 0 }, { 0, INT32_MAX } },
	{ "PtyStatus", primitivePtyStatus, "p", { 0 }, { 0 } },
	{ "PtyPid", primitivePtyPid, "p", { 0 }, { 0 } },
	{ "PtyClose", primitivePtyClose, "p", { 0 }, { 0 } },
	{ "CairoBind", primitiveCairoBind, "s", { 0 }, { 0 } },
	{ "PainterNew", primitivePainterNew, "dfW", { 0 }, { 0 } },
	{ "PainterPaint", primitivePainterPaint, "gPiiwiiwxbxw", { 0, 0, 1, 1, 0, 1, 1 }, { 0, 0, 65535, 65535, 0, 65535, 65535 } },
	{ "Release", primitiveRelease, "h", { 0 }, { 0 } },
	{ "ReleaseAll", primitiveReleaseAll, "", { 0 }, { 0 } },
};
#define SPECS (sizeof specs / sizeof specs[0])

/* Valid arguments, in objects of their own */
static void
validArguments(const Spec *s, sqInt terminal, sqInt pty, sqInt painter, sqInt *args)
{
	const int isPaint = strcmp(s->name, "PainterPaint") == 0;
	int i, isFrame = strcmp(s->name, "TerminalFrame") == 0, isKey = strcmp(s->name, "TerminalKey") == 0;
	int isSignal = strcmp(s->name, "PtySignal") == 0;

	for (i = 0; s->kinds[i] != 0; i++) {
		switch (s->kinds[i]) {
		case 't': case 'h': args[i] = terminal; break;
		case 'p': args[i] = pty; break;
		case 'g': args[i] = painter; break;
		case 's': args[i] = fake_bytes(fakeByteString, "fake", 4); break;
		case 'P': args[i] = fake_new(fakeBitmap, 20 * 20); break;
		case 'w': args[i] = newWords(32); break;
		case 'd': args[i] = bytes(i == 0 ? "/bin/sleep" : "/"); break;
		case 'z': args[i] = i == 1 ? BLOCK("sleep\0" "100\0") : BLOCK("A=1\0"); break;
		case 'i': args[i] = I(isSignal ? 0 : s->lo[i] > 20 ? s->lo[i] : s->hi[i] < 20 ? s->lo[i] : isKey ? 21 : 20); break;
		case 'n': args[i] = I(-1); break;
		case 'x': args[i] = I(isPaint && i == 10 ? 0 : 1); break;
		case 'o': args[i] = fakeTrueObject; break;
		case 'f': args[i] = fake_small_float(20.0); break;
		case 'b': args[i] = bytes("b"); break;
		case 'B': args[i] = newBytes(64); break;
		case 'W': args[i] = newWords(isFrame && i == 2 ? 20 * 5 * 4 : 32); break;
		}
	}
	if (isPaint) {		/* one cell in 20 x 20 pixels */
		args[5] = args[6] = I(1);
	}
}

#define WRONG 14

/* An object that is no argument of any primitive but for its kind */
static sqInt
wrongObject(int i)
{
	static const uint32_t w[4] = { 1, 2, 3, 4 };
	static const uint8_t digits[8] = { 0, 0, 0, 0, 0, 0, 0, 64 };

	switch (i) {
	case 0: return fakeNil;
	case 1: return fakeTrueObject;
	case 2: return I(1);
	case 3: return fake_character('a');
	case 4: return fake_small_float(1.0);
	case 5: return fake_large(digits, 8, 0);
	case 6: return fake_bytes(fakeByteString, "abcdefgh", 8);
	case 7: return fake_bytes(fakeByteSymbol, "abcdefgh", 8);
	case 8: return fake_words(fakeBitmap, w, 4);
	case 9: return fake_words(fakeWideString, w, 4);
	case 10: return fake_new(fakeArray, 4);
	case 11: return fake_forwarder();
	case 12: return bytes("abcdefgh");
	default: return newWords(64);
	}
}

static int
isRight(char kind, int wrong)
{
	switch (kind) {
	case 'n': return wrong == 0 || wrong == 2;
	case 'o': return wrong == 1;
	case 'i': case 'x': return wrong == 2;
	case 'f': return wrong == 4;
	case 'b': case 'B': case 'd': return wrong == 12;
	case 'W': case 'w': return wrong == 13;
	case 's': return wrong == 6;
	case 'P': return wrong == 8;
	default: return 0;
	}
}

typedef struct {
	int n;
	sqInt oop[13];
	size_t size[13];
	unsigned char *copy[13];
} Snapshot;

static void
take(Snapshot *s, int n, const sqInt *args)
{
	int i;

	for (i = s->n = 0; i < n; i++) {
		if (fake_is_object(args[i]) && fake_format(args[i]) >= 9) {
			s->oop[s->n] = args[i];
			s->size[s->n] = fake_body_bytes(args[i]);
			s->copy[s->n] = malloc(s->size[s->n] + 1);
			memcpy(s->copy[s->n], fake_body(args[i]), s->size[s->n]);
			s->n++;
		}
	}
}

static int
unchanged(Snapshot *s)
{
	int i, same = 1;

	for (i = 0; i < s->n; i++) {
		same &= memcmp(s->copy[i], fake_body(s->oop[i]), s->size[i]) == 0;
		free(s->copy[i]);
	}
	return same;
}

/* The call must fail with code and write into no argument */
static void
mustFail(const Spec *s, int nargs, const sqInt *args, sqInt code, const char *why, int argument)
{
	Snapshot snapshot;
	FakeAnswer a;

	take(&snapshot, nargs, args);
	a = call(__LINE__, s->name, s->primitive, nargs, args);
	CHECKF(a.code == code, "%s, argument %d, %s: code %d, not %d", s->name, argument, why, (int)a.code, (int)code);
	CHECKF(unchanged(&snapshot), "%s, argument %d, %s: an argument was written", s->name, argument, why);
	CHECK(a.allocated == 0);
}

static void
testArguments(const Spec *s)
{
	const int n = (int)strlen(s->kinds);
	const size_t mark = fake_mark();
	const sqInt terminal = newTerminal(), stale = newTerminal();
	const sqInt forged = I(fake_int_value(terminal) ^ ((sqInt)3 << 57));	/* a pseudo-terminal's, of no slot */
	const sqInt pty = newPty("exec sleep 100"), stalePty = newPty("exec sleep 100");
	const sqInt painter = newPainter(), stalePainter = newPainter();
	sqInt args[13];
	FakeAnswer a;
	int i, j;

	CHECK(CALL(Release, 1, stale).code == 0 && CALL(Release, 1, stalePty).code == 0 && CALL(Release, 1, stalePainter).code == 0);
	/* the arguments are good; Release and ReleaseAll come last, by themselves */
	if (s->kinds[0] != 'h' && strcmp(s->name, "ReleaseAll") != 0) {
		validArguments(s, terminal, pty, painter, args);
		a = call(__LINE__, s->name, s->primitive, n, args);
		CHECKF(a.code == 0 && a.returned, "%s: the good call fails with %d", s->name, (int)a.code);
		if (strcmp(s->name, "TerminalNew") == 0 || strcmp(s->name, "PtySpawn") == 0 || strcmp(s->name, "PainterNew") == 0) {
			CHECK(CALL(Release, 1, a.value).code == 0);
		}
	}
	args[n] = fakeNil;
	mustFail(s, n + 1, args, PrimErrBadNumArgs, "one more", 0);
	if (n > 0) {
		mustFail(s, n - 1, args, PrimErrBadNumArgs, "one less", 0);
		mustFail(s, 0, args, PrimErrBadNumArgs, "none", 0);
	}
	for (i = 0; i < n; i++) {
		const char kind = s->kinds[i];

		for (j = 0; j < WRONG; j++) {
			if (!isRight(kind, j)) {
				validArguments(s, terminal, pty, painter, args);
				args[i] = wrongObject(j);
				mustFail(s, n, args, BAD_ARGUMENT, "wrong class", i + 1);
			}
		}
		if (kind == 't' || kind == 'h') {
			validArguments(s, terminal, pty, painter, args);
			args[i] = stale;
			mustFail(s, n, args, PrimErrNotFound, "released", i + 1);
			args[i] = forged;
			mustFail(s, n, args, kind == 't' ? BAD_ARGUMENT : PrimErrNotFound, "a PTY's handle", i + 1);
			args[i] = I(-1);
			mustFail(s, n, args, BAD_ARGUMENT, "-1", i + 1);
		}
		if (kind == 'p') {
			validArguments(s, terminal, pty, painter, args);
			args[i] = stalePty;
			mustFail(s, n, args, PrimErrNotFound, "released", i + 1);
			args[i] = terminal;
			mustFail(s, n, args, BAD_ARGUMENT, "a terminal's handle", i + 1);
		}
		if (kind == 'g') {
			validArguments(s, terminal, pty, painter, args);
			args[i] = stalePainter;
			mustFail(s, n, args, PrimErrNotFound, "released", i + 1);
			args[i] = terminal;
			mustFail(s, n, args, BAD_ARGUMENT, "a terminal's handle", i + 1);
		}
		if (kind == 's') {
			args[i] = fake_new(fakeByteString, 0);
			mustFail(s, n, args, BAD_ARGUMENT, "empty", i + 1);
			args[i] = fake_bytes(fakeByteString, "fake\0", 5);
			mustFail(s, n, args, BAD_ARGUMENT, "with a 0", i + 1);
			args[i] = fake_bytes(fakeByteString, memset((char[256]){ 0 }, 'a', 256), 256);
			mustFail(s, n, args, BAD_ARGUMENT, "of 256 bytes", i + 1);
		}
		if (kind == 'd') {
			validArguments(s, terminal, pty, painter, args);
			args[i] = newBytes(0);
			mustFail(s, n, args, BAD_ARGUMENT, "empty", i + 1);
			args[i] = BLOCK("/bin\0");
			mustFail(s, n, args, BAD_ARGUMENT, "with a 0", i + 1);
		}
		if (kind == 'z') {
			validArguments(s, terminal, pty, painter, args);
			args[i] = BLOCK("a\0b");
			mustFail(s, n, args, BAD_ARGUMENT, "without the last 0", i + 1);
		}
		if (kind == 'i') {
			validArguments(s, terminal, pty, painter, args);
			args[i] = I(s->lo[i] - 1);
			mustFail(s, n, args, BAD_ARGUMENT, "below its range", i + 1);
			if (s->hi[i] < ((sqInt)1 << 60) - 1) {
				args[i] = I(s->hi[i] + 1);
				mustFail(s, n, args, BAD_ARGUMENT, "above its range", i + 1);
				args[i] = I(((sqInt)1 << 60) - 1);
				mustFail(s, n, args, BAD_ARGUMENT, "the largest", i + 1);
			}
			args[i] = I(-((sqInt)1 << 60));
			mustFail(s, n, args, BAD_ARGUMENT, "the smallest", i + 1);
		}
		if (kind == 'B' || kind == 'W' || kind == 'P') {
			validArguments(s, terminal, pty, painter, args);
			fake_set_immutable(args[i], 1);
			mustFail(s, n, args, PrimErrNoModification, "read-only", i + 1);
			for (j = 0; j < n; j++) {
				if (j != i && ((kind == 'W' && s->kinds[j] == 'W') || (kind == 'B' && s->kinds[j] == 'b'))) {
					validArguments(s, terminal, pty, painter, args);
					args[i] = args[j];
					mustFail(s, n, args, BAD_ARGUMENT, "shared", i + 1);
				}
			}
		}
		if (strchr("bdzsw", kind) != NULL) {	/* what is only read may be read-only */
			validArguments(s, terminal, pty, painter, args);
			fake_set_immutable(args[i], 1);
			a = call(__LINE__, s->name, s->primitive, n, args);
			CHECK(a.code == 0);
			if (strcmp(s->name, "PtySpawn") == 0 || strcmp(s->name, "PainterNew") == 0) {
				CHECK(CALL(Release, 1, a.value).code == 0);
			}
		}
	}
	CHECK(CALL(Release, 1, terminal).code == 0);
	CHECK(CALL(Release, 1, pty).code == 0);
	CHECK(CALL(Release, 1, painter).code == 0);
	fake_release(mark);
}


/*** What they answer ***/

static void
testModule(void)
{
	const int64_t limits[] = { 1 << 17, 256, 64 << 20, 64 };
	sqInt t = newTerminal(), u;
	FakeAnswer a;
	int i;

	for (i = 0; i < 3000 && gvChildren() != 0; i++) {	/* (of the tests before) */
		pollhost_run(1);
	}
	a = CALL(Info, 0, 0);
	CHECK(a.code == 0 && fake_class_of(a.value) == fakeArray && fake_size(a.value) == 6);
	CHECK(fake_slot(a.value, 0) == I(1));
	CHECK(holds(fake_slot(a.value, 1), fakeByteString, GV_VERSION));
	CHECK(holds(fake_slot(a.value, 2), fakeByteString, "1.1.0"));
	CHECK(holds(fake_slot(a.value, 3), fakeByteString, "linux-x86_64") || holds(fake_slot(a.value, 3), fakeByteString, "linux-aarch64")
	   || holds(fake_slot(a.value, 3), fakeByteString, "macos-x86_64") || holds(fake_slot(a.value, 3), fakeByteString, "macos-aarch64"));
	CHECK(fake_size(fake_slot(a.value, 4)) == 4 && fake_size(fake_slot(a.value, 5)) == 5);
	for (i = 0; i < 4; i++) {
		CHECK(fake_slot(fake_slot(a.value, 4), (size_t)i) == I(limits[i]));
		CHECK(fake_slot(fake_slot(a.value, 5), (size_t)i + 1) == I(0));
	}
	CHECK(fake_slot(fake_slot(a.value, 5), 0) == I(1));

	a = CALL(ErrorString, 1, I(13));
	CHECK(a.code == 0 && holds(a.value, fakeByteString, "Permission denied"));

	/* without room in the heap: the VM collects and calls again */
	for (i = 0; i < 6; i++) {
		fake_set_budget(i, PrimErrNoMemory);
		CHECK(CALL(Info, 0, 0).code == PrimErrNoMemory);
	}
	fake_set_budget(0, PrimErrNoMemory);
	CHECK(CALL(ErrorString, 1, I(13)).code == PrimErrNoMemory);
	CHECK(CALL(TerminalTitle, 1, t).code == PrimErrNoMemory);
	fake_set_budget(-1, 0);

	u = newTerminal();
	CHECK(CALL(Release, 1, u).value == fakeTrueObject);
	u = newTerminal();
	CHECK(CALL(ReleaseAll, 0, 0).value == I(2));
	CHECK(CALL(TerminalIsHeld, 1, t).code == PrimErrNotFound);
	CHECK(CALL(Release, 1, u).code == PrimErrNotFound);
	CHECK(CALL(ReleaseAll, 0, 0).value == I(0));
}

static void
testTerminal(void)
{
	sqInt t = newTerminal(), header = newWords(32), grid = newWords(20 * 5 * 4), dirty = newWords(5), clusters = newBytes(64);
	sqInt into = newBytes(64), big = newBytes(1 << 20), max = ((sqInt)1 << 60) - 1;
	const uint32_t *h = fake_body(header), *g = fake_body(grid);
	FakeAnswer a;

#define FEED(s) CHECK(CALL(TerminalFeed, 4, t, bytes(s), I(1), I((sqInt)strlen(s))).value == I((sqInt)strlen(s)))
	FEED("\033]2;title\aab");
	a = CALL(TerminalTitle, 1, t);
	CHECK(a.code == 0 && holds(a.value, fakeByteArray, "title"));
	/* a part of the bytes, and none */
	CHECK(CALL(TerminalFeed, 4, t, bytes("xcdy"), I(2), I(2)).value == I(2));
	CHECK(CALL(TerminalFeed, 4, t, bytes("xy"), I(3), I(0)).value == I(0));
	CHECK(CALL(TerminalFeed, 4, t, bytes(""), I(1), I(0)).value == I(0));
	CHECK(CALL(TerminalFeed, 4, t, bytes("xy"), I(0), I(1)).code == PrimErrBadIndex);
	CHECK(CALL(TerminalFeed, 4, t, bytes("xy"), I(1), I(3)).code == PrimErrBadIndex);
	CHECK(CALL(TerminalFeed, 4, t, bytes("xy"), I(2), I(2)).code == PrimErrBadIndex);
	CHECK(CALL(TerminalFeed, 4, t, bytes("xy"), I(4), I(0)).code == PrimErrBadIndex);
	CHECK(CALL(TerminalFeed, 4, t, bytes("xy"), I(1), I(-1)).code == PrimErrBadIndex);
	CHECK(CALL(TerminalFeed, 4, t, bytes("xy"), I(max), I(max)).code == PrimErrBadIndex);
	CHECK(CALL(TerminalFeed, 4, t, bytes("xy"), I(max), I(0)).code == PrimErrBadIndex);
	CHECK(CALL(TerminalFeed, 4, t, bytes("xy"), I(-max), I(1)).code == PrimErrBadIndex);
	CHECK(CALL(TerminalFrame, 5, t, header, grid, dirty, clusters).value == I(5));
	CHECK(h[GV_H_COLUMNS] == 20 && h[GV_H_ROWS] == 5 && g[0] == 'a' && g[4] == 'b' && g[8] == 'c' && g[12] == 'd' && g[16] == 0);

	/* the time of one call ends before a million slow bytes */
	{
		size_t i;
		char *p = fake_body(big);

		for (i = 0; i < 1 << 20; i++) {
			p[i] = "a\033[65535b"[i % 9];
		}
		a = CALL(TerminalFeed, 4, t, big, I(1), I(1 << 20));
		CHECKF(a.code == 0 && fake_int_value(a.value) > 0 && fake_int_value(a.value) < 1 << 20, "a slow feed");
	}

	/* one too small */
	CHECK(CALL(TerminalFrame, 5, t, newWords(31), grid, dirty, clusters).code == BAD_ARGUMENT);
	CHECK(CALL(TerminalFrame, 5, t, header, newWords(20 * 5 * 4 - 1), dirty, clusters).value == I(-3));
	CHECK(CALL(TerminalFrame, 5, t, header, grid, newWords(4), clusters).value == I(-3));
	CHECK(CALL(TerminalFrame, 5, t, header, newWords(0), newWords(0), newBytes(0)).value == I(-3));
	CHECK(CALL(TerminalFrame, 5, t, header, grid, dirty, newBytes(0)).value == I(5));

	CHECK(CALL(TerminalKey, 8, t, I(1), I(78), I(0), I(0), bytes(""), I(0), into).value == I(3));
	CHECK(memcmp(fake_body(into), "\033[A", 3) == 0);
	CHECK(CALL(TerminalKey, 8, t, I(1), I(78), I(0), I(0), bytes(""), I(0), newBytes(2)).value == I(-3));
	CHECK(CALL(TerminalKey, 8, t, I(1), I(78), I(0), I(0), bytes(""), I(0), newBytes(0)).value == I(-3));
	FEED("\033[?1000h\033[?1006h\033[?1004h\033[?2004h");
	CHECK(CALL(TerminalMouse, 8, t, I(0), I(1), I(0), fakeTrueObject, fake_small_float(20), fake_boxed_float(40), into).value == I(9));
	CHECK(memcmp(fake_body(into), "\033[<0;3;3M", 9) == 0);
	CHECK(CALL(TerminalMouse, 8, t, I(0), I(1), I(0), fakeTrueObject, fake_small_float(20), fake_small_float(40), newBytes(8)).value == I(-3));
	CHECK(CALL(TerminalMouse, 8, t, I(0), I(1), I(0), fakeTrueObject, fake_boxed_float(1e300), fake_small_float(40), into).code == BAD_ARGUMENT);
	CHECK(CALL(TerminalPaste, 3, t, bytes("ab"), newBytes(14)).value == I(14));
	CHECK(CALL(TerminalPaste, 3, t, bytes("ab"), newBytes(13)).value == I(-3));
	CHECK(CALL(TerminalPaste, 3, t, bytes(""), newBytes(12)).value == I(12));
	CHECK(CALL(TerminalFocus, 3, t, fakeFalseObject, into).value == I(3));
	CHECK(memcmp(fake_body(into), "\033[O", 3) == 0);
	CHECK(CALL(TerminalFocus, 3, t, fakeTrueObject, newBytes(2)).value == I(-3));
	FEED("\033[H\033[6n");
	CHECK(CALL(TerminalTakeReply, 2, t, newBytes(0)).value == I(0));
	CHECK(CALL(TerminalTakeReply, 2, t, newBytes(5)).value == I(5));
	CHECK(CALL(TerminalTakeReply, 2, t, into).value == I(1));

	CHECK(CALL(TerminalIsHeld, 1, t).value == fakeFalseObject);
	FEED("\033[?2026h");
	CHECK(CALL(TerminalIsHeld, 1, t).value == fakeTrueObject);
	CHECK(CALL(TerminalScroll, 2, t, fakeNil).value == I(0));
	CHECK(CALL(TerminalScroll, 2, t, I(max)).value == I(0));
	CHECK(CALL(TerminalScroll, 2, t, I(-max - 1)).value == I(0));
	CHECK(CALL(TerminalSetColors, 3, t, I(0xFFFFFF), I(0)).value == I(0));
	CHECK(CALL(TerminalResize, 5, t, I(65535), I(65535), I(8), I(16)).code == LIMIT_EXCEEDED);
	CHECK(CALL(TerminalResize, 5, t, I(21), I(5), I(8), I(16)).value == I(0));
	CHECK(CALL(TerminalFrame, 5, t, header, grid, dirty, clusters).value == I(-3));
	CHECK(h[GV_H_COLUMNS] == 21 && h[GV_H_ROWS] == 5);
	CHECK(CALL(TerminalNew, 5, I(513), I(256), I(8), I(16), I(0)).code == LIMIT_EXCEEDED);
	CHECK(CALL(TerminalResize, 5, t, I(513), I(256), I(8), I(16)).code == LIMIT_EXCEEDED);
	CHECK(CALL(Release, 1, t).code == 0);
}

/* Until the program has ended, as the image does; answers the bytes fed */
static sqInt
pumpToTheEnd(sqInt p, sqInt t)
{
	sqInt fed = 0;
	int i;

	for (i = 0; i < 1000; i++) {
		const FakeAnswer a = CALL(PtyPump, 3, p, t, I(3000));
		const sqInt v = fake_int_value(a.value);

		CHECK(a.code == 0 && v >= 0);
		fed += v >> 2;
		if ((v & 3) == 0) {
			return fed;
		}
		if ((v & 3) != 1) {
			pollhost_wait(7, 100);
		}
	}
	CHECKF(0, "the program does not end");
	return fed;
}

static void
testPty(void)
{
	sqInt t = newTerminal(), p = newPty("printf hello; exit 3"), info, big;
	FakeAnswer a;
	int i;

	CHECK(fake_is_int(CALL(PtyPid, 1, p).value) && fake_int_value(CALL(PtyPid, 1, p).value) > 0);
	info = CALL(Info, 0, 0).value;
	CHECK(fake_slot(fake_slot(info, 5), 1) == I(1) && fake_slot(fake_slot(info, 5), 3) == I(1));
	CHECK(pollhost_wait(7, 2000));		/* the signal came through the VM */
	CHECK(pumpToTheEnd(p, t) == 5);
	CHECK(CALL(PtyStatus, 1, p).value == I(3));
	info = CALL(Info, 0, 0).value;
	CHECK(fake_slot(fake_slot(info, 5), 1) == I(1) && fake_slot(fake_slot(info, 5), 3) == I(0));
	CHECK(CALL(PtySignal, 2, p, I(15)).value == I(-3));	/* ESRCH */
	CHECK(CALL(Release, 1, p).value == fakeTrueObject);

	p = newPty("stty raw -echo; printf go; head -c 100; exit 0");
	CHECK(CALL(PtyStatus, 1, p).value == fakeNil);
	CHECK(CALL(PtyWrite, 4, p, bytes("xcdy"), I(2), I(3)).code == 0);
	CHECK(CALL(PtyWrite, 4, p, bytes("xcdy"), I(1), I(1)).code == 0);
	CHECK(CALL(PtyWrite, 4, p, bytes("xy"), I(3), I(0)).value == I(0));
	CHECK(CALL(PtyWrite, 4, p, bytes("xy"), I(0), I(1)).code == PrimErrBadIndex);
	CHECK(CALL(PtyWrite, 4, p, bytes("xy"), I(2), I(2)).code == PrimErrBadIndex);
	CHECK(CALL(PtyWrite, 4, p, bytes("xy"), I(1), I(-1)).code == PrimErrBadIndex);
	big = newBytes((64 << 20) - (64 << 10) + 1);
	CHECK(CALL(PtyWrite, 4, p, big, I(1), I((sqInt)fake_size(big))).code == LIMIT_EXCEEDED);
	CHECK(CALL(PtyResize, 5, p, I(30), I(10), I(0), I(INT32_MAX)).value == I(0));
	CHECK(CALL(PtySignal, 2, p, I(9999)).value == I(-22));	/* EINVAL */
	CHECK(CALL(PtySignal, 2, p, I(9)).value == I(0));
	CHECK(CALL(PtyClose, 1, p).value == fakeTrueObject);
	CHECK(CALL(PtyClose, 1, p).value == fakeTrueObject);
	CHECK(CALL(PtyPump, 3, p, t, I(3000)).code == PrimErrInappropriate);
	CHECK(CALL(PtyWrite, 4, p, bytes("xy"), I(1), I(1)).code == PrimErrInappropriate);
	CHECK(CALL(PtyResize, 5, p, I(30), I(10), I(0), I(0)).code == PrimErrInappropriate);
	for (i = 0; i < 100 && (a = CALL(PtyStatus, 1, p)).value == fakeNil; i++) {
		pollhost_wait(7, 100);
	}
	CHECK(a.value == I(256 + 9));
	CHECK(CALL(Release, 1, p).value == fakeTrueObject);
	CHECK(CALL(PtyStatus, 1, p).code == PrimErrNotFound);

	/* where a start fails: the stage and the errno */
#define SPAWN(path, directory) CALL(PtySpawn, 9, bytes(path), BLOCK("a\0"), bytes(""), bytes(directory), I(80), I(24), I(0), I(0), I(7))
	CHECK(SPAWN("/no/such", "/").value == I(-(3 << 16 | 2)));
	CHECK(SPAWN("/bin/sh", "/no/such").value == I(-(2 << 16 | 2)));
	CHECK(CALL(PtySpawn, 9, bytes("/bin/sh"), bytes(""), bytes(""), bytes("/"), I(80), I(24), I(0), I(0), I(7)).code == BAD_ARGUMENT);
	CHECK(CALL(Release, 1, t).code == 0);
}

static void
testPainter(void)
{
	const uint32_t red[4] = { 'e', 0xFF0000, 0x000080, 1u << 20 };
	sqInt g, metrics = newWords(3), bits = fake_new(fakeBitmap, 8 * 16), grid = fake_words(fakeWordArray, red, 4);
	sqInt dirty = newWords(1), clusters = BLOCK("\0\0\0\0\3\0\0\0e\314\201\0"), cursor = newWords(4), painters[64], max = ((sqInt)1 << 60) - 1;
	const uint32_t *m = fake_body(metrics), *pixels = fake_body(bits);
	int i, ink = 0;

	CHECK(CALL(CairoBind, 1, fake_bytes(fakeByteString, "nothing", 7)).code == PrimErrNotFound);
	CHECK(CALL(CairoBind, 1, fake_bytes(fakeByteString, "without cairo_show_glyphs", 25)).code == PrimErrNotFound);
	CHECK(CALL(CairoBind, 1, fake_bytes(fakeByteString, "old", 3)).code == PrimErrUnsupported);
	CHECK(CALL(CairoBind, 1, fake_bytes(fakeByteString, "fake", 4)).value == I(FAKECAIRO_VERSION));

	g = CALL(PainterNew, 3, bytes("Any Mono"), fake_small_float(14), metrics).value;
	CHECK(m[0] == 8 && m[1] == 16 && m[2] == 12);
	CHECK(CALL(PainterNew, 3, bytes("Any Mono"), fake_boxed_float(1e300), metrics).code == BAD_ARGUMENT);
	CHECK(CALL(PainterNew, 3, bytes("Any Mono"), fake_small_float(0.5), metrics).code == BAD_ARGUMENT);
	CHECK(CALL(PainterNew, 3, bytes("Any \377"), fake_small_float(14), metrics).code == BAD_ARGUMENT);
	CHECK(CALL(PainterNew, 3, bytes("Any Mono"), fake_small_float(14), newWords(2)).code == BAD_ARGUMENT);
	CHECK(fake_slot(fake_slot(CALL(Info, 0, 0).value, 5), 2) == I(1));

#define PAINT(bits, w, h, grid, c, r, dirty, n, clusters, size, cursor) \
	CALL(PainterPaint, 12, g, bits, I(w), I(h), grid, I(c), I(r), dirty, I(n), clusters, I(size), cursor)
	/* one too small, or too large */
	CHECK(PAINT(fake_new(fakeBitmap, 8 * 16 - 1), 8, 16, grid, 1, 1, dirty, 1, clusters, 12, cursor).code == BAD_ARGUMENT);
	CHECK(PAINT(fake_new(fakeBitmap, 8 * 16 + 1), 8, 16, grid, 1, 1, dirty, 1, clusters, 12, cursor).code == BAD_ARGUMENT);
	CHECK(PAINT(bits, 16, 8, grid, 1, 1, dirty, 1, clusters, 12, cursor).code == BAD_ARGUMENT);
	CHECK(PAINT(bits, 8, 16, newWords(3), 1, 1, dirty, 1, clusters, 12, cursor).code == BAD_ARGUMENT);
	CHECK(PAINT(bits, 8, 16, newWords(8), 2, 1, dirty, 1, clusters, 12, cursor).code == BAD_ARGUMENT);
	CHECK(PAINT(bits, 8, 16, grid, 65535, 65535, dirty, 1, clusters, 12, cursor).code == BAD_ARGUMENT);
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 1, clusters, 12, newWords(3)).code == BAD_ARGUMENT);
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 2, clusters, 12, cursor).code == PrimErrBadIndex);
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, -1, clusters, 12, cursor).code == PrimErrBadIndex);
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, max, clusters, 12, cursor).code == PrimErrBadIndex);
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 1, clusters, 13, cursor).code == PrimErrBadIndex);
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 1, clusters, -1, cursor).code == PrimErrBadIndex);
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 1, clusters, 10, cursor).code == PrimErrBadIndex);
	((uint32_t *)fake_body(dirty))[0] = 1;
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 1, clusters, 12, cursor).code == PrimErrBadIndex);
	((uint32_t *)fake_body(dirty))[0] = 0;
	((uint32_t *)fake_body(cursor))[2] = 5;
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 1, clusters, 12, cursor).code == BAD_ARGUMENT);
	((uint32_t *)fake_body(cursor))[2] = 0;
	for (i = 0; i < 8 * 16; i++) {
		CHECK(pixels[i] == 0);
	}
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 0, newBytes(0), 0, cursor).value == I(0));
	CHECK(pixels[0] == 0);
	CHECK(PAINT(bits, 8, 16, newWords(100), 1, 1, dirty, 1, newBytes(0), 0, cursor).value == I(0));	/* a larger grid */
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 1, clusters, 12, cursor).value == I(0));
	for (i = 0; i < 8 * 16; i++) {
		CHECK(pixels[i] == 0xFF000080 || pixels[i] == 0xFFFF0000);
		ink += pixels[i] == 0xFFFF0000;
	}
	CHECK(ink > 0);
	/* what cairo answers */
	fakecairo_fail(0, 11);
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 1, clusters, 12, cursor).value == I(-11));
	fakecairo_fail(1, 11);
	CHECK(CALL(PainterNew, 3, bytes("Any Mono"), fake_small_float(14), metrics).value == I(-11));
	fakecairo_fail(1, 1);
	CHECK(CALL(PainterNew, 3, bytes("Any Mono"), fake_small_float(14), metrics).code == PrimErrNoCMemory);
	fakecairo_fail(-1, 0);
	for (i = 1; i < 64; i++) {
		painters[i] = newPainter();
	}
	CHECK(CALL(PainterNew, 3, bytes("Any Mono"), fake_small_float(14), metrics).code == LIMIT_EXCEEDED);
	for (i = 1; i < 64; i++) {
		CHECK(CALL(Release, 1, painters[i]).value == fakeTrueObject);
	}
	CHECK(CALL(Release, 1, g).value == fakeTrueObject);
	CHECK(PAINT(bits, 8, 16, grid, 1, 1, dirty, 1, clusters, 12, cursor).code == PrimErrNotFound);
	CHECK(fakecairo_objects() == 0);
}

/* Any primitive with any arguments: no crash, no broken rule of the VM */
static void
testRandom(long rounds)
{
	const size_t mark = fake_mark();
	sqInt terminals[4], ptys[4], painters[2], args[13];
	long round;
	int i;

	for (i = 0; i < 4; i++) {
		terminals[i] = newTerminal();
		ptys[i] = newPty("exec cat");
	}
	painters[0] = newPainter();
	painters[1] = newPainter();
	for (round = 0; round < rounds; round++) {
		const Spec *s = &specs[below(SPECS)];
		const int n = (int)strlen(s->kinds);
		FakeAnswer a;

		if (below(50) != 0 && (s->kinds[0] == 'h' || strcmp(s->name, "ReleaseAll") == 0)) {
			continue;	/* (else there is seldom a live terminal) */
		}
		validArguments(s, terminals[below(4)], ptys[below(4)], painters[below(2)], args);
		for (i = 0; i < n; i++) {
			if (below(8) == 0) {
				args[i] = wrongObject((int)below(WRONG));
			} else if (strcmp(s->name, "PtySignal") == 0) {
				args[i] = i == 0 ? args[0] : I((sqInt)below(20) * 10);	/* 0, 10, 20... */
			} else if (s->kinds[i] == 'i') {
				args[i] = I(below(4) != 0 ? (sqInt)below(300) : (sqInt)below(70000));
			} else if (s->kinds[i] == 'x' || s->kinds[i] == 'n') {
				args[i] = I((sqInt)below(5) - 1);
			} else if (s->kinds[i] == 'b' || s->kinds[i] == 'B') {
				args[i] = newBytes(below(100));
				if (s->kinds[i] == 'b') {
					size_t k;

					for (k = 0; k < fake_size(args[i]); k++) {
						((uint8_t *)fake_body(args[i]))[k] = below(3) == 0 ? (uint8_t)"\033[?;0123hlmnc"[below(13)] : (uint8_t)below(256);
					}
				}
			} else if (s->kinds[i] == 'W') {
				args[i] = newWords(below(3) == 0 ? below(500) : 2000);
			} else if (s->kinds[i] == 'w') {
				args[i] = newWords(2000);
				if (below(3) == 0) {
					size_t k;

					for (k = 0; k < 2000; k++) {
						((uint32_t *)fake_body(args[i]))[k] = below(4) == 0 ? below(0x7FFFFFFF) : below(i == 4 ? 200 : 4);
					}
				}
			}
			/* (else no picture fits) */
			if (strcmp(s->name, "PainterPaint") == 0 && s->kinds[i] == 'i' && below(8) != 0) {
				args[i] = i < 4 ? I(100) : I(1 + (sqInt)below(i == 5 ? 13 : 7));
			}
			if (s->kinds[i] == 'P' && below(8) != 0) {
				args[i] = fake_new(fakeBitmap, 100 * 100);
			}
		}
		a = call(__LINE__, s->name, s->primitive, n + (below(50) == 0), args);
		CHECKF(a.code >= 0 && a.code <= 15, "%s failed with %d", s->name, (int)a.code);
		if (strcmp(s->name, "PainterNew") == 0 && a.code == 0) {
			CALL(Release, 1, a.value);
		}
		for (i = 0; i < 2; i++) {
			if (CALL(PainterPaint, 12, painters[i], fake_new(fakeBitmap, 128), I(8), I(16), newWords(4), I(1), I(1), newWords(1), I(1),
				newBytes(0), I(0), newWords(4)).code != 0) {
				painters[i] = newPainter();
			}
		}
		if (strcmp(s->name, "TerminalNew") == 0 && a.code == 0) {
			CALL(Release, 1, terminals[0]);
			terminals[0] = a.value;
		}
		for (i = 0; i < 4 && s->kinds[0] != 't'; i++) {
			if (CALL(TerminalIsHeld, 1, terminals[i]).code != 0) {
				terminals[i] = newTerminal();
			}
		}
		if (strcmp(s->name, "PtySpawn") == 0 && a.code == 0 && fake_int_value(a.value) > 0) {
			CALL(Release, 1, ptys[0]);
			ptys[0] = a.value;
		}
		for (i = 0; i < 4 && (s->kinds[0] == 'h' || s->kinds[0] == 0 || s->kinds[0] == 'p'); i++) {
			if (CALL(PtyWrite, 4, ptys[i], newBytes(1), I(1), I(1)).code != 0) {	/* released, or closed */
				CALL(Release, 1, ptys[i]);
				ptys[i] = newPty("exec cat");
			}
		}
		pollhost_run(0);
		fake_release(mark);
	}
	CALL(ReleaseAll, 0, 0);
}

int
main(int argc, char **argv)
{
	struct VirtualMachine *vm = fake_init();
	size_t i;
	sqInt t;

	setvbuf(stdout, NULL, _IOLBF, 0);
	fake_on_signal(pollhost_signal);
	fake_on_load(fakecairo_load, fakecairo_find);
	CHECK(setInterpreter(vm) != 0);
	CHECK(initialiseModule() == 1);
	CHECK(strncmp(getModuleName(), "GhosttyPlugin", 13) == 0);
#define DEPTH(name) CHECK(primitive##name##AccessorDepth == 0);
	PRIMITIVES(DEPTH)
	CHECK(CALL(PainterNew, 3, bytes("Any Mono"), fake_small_float(14), newWords(3)).code == PrimErrUnsupported);
	CHECK(CALL(CairoBind, 1, fake_bytes(fakeByteString, "fake", 4)).value == I(FAKECAIRO_VERSION));
	for (i = 0; i < SPECS; i++) {
		testArguments(&specs[i]);
	}
	testModule();
	testTerminal();
	testPty();
	testPainter();
	testRandom(argc > 1 ? atol(argv[1]) : 20000);
	/* loaded again: the old handles are stale */
	t = newTerminal();
	newPainter();
	newPty("exec cat");
#ifdef __GLIBC__
	CHECK(shutdownModule() == 1);
#else
	CHECK(shutdownModule() == 0);	/* a program was started: the handler of fork() stays */
	CHECK(CALL(TerminalIsHeld, 1, t).code == 0);
	CALL(ReleaseAll, 0, 0);
#endif
	CHECK(initialiseModule() == 1);
	CHECK(CALL(TerminalIsHeld, 1, t).code == PrimErrNotFound);
	t = shutdownModule();
#ifdef __GLIBC__
	CHECK(t == 1 && pollhost_enabled() == 0);
#endif
	CHECK(pollhost_mistakes() == 0);
	CHECK(fakecairo_objects() == 0);
	fake_free_all();
	printf("gluetest: %ld checks, %ld failures\n", checks, failures);
	return failures != 0;
}
