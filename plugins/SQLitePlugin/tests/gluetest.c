/* gluetest.c -- tests of the SQLitePlugin's glue (src/common/SQLitePlugin.c)
 * against a fake VM (fakevm.c) and the real engine with SQLite 3.54.1, built
 * with AddressSanitizer and UndefinedBehaviorSanitizer by run-c-tests.sh
 * (lane glue): once as the glue of a shared library, once with
 * -DSQUEAK_BUILTIN_PLUGIN (GLUE_BUILTIN here), where the primitives are
 * static and found by name in SQLitePlugin_exports, as the Emscripten VM
 * finds them.  The checks (SPEC 3.2, 3.10, 3.11, 3.12, 5.1):
 *
 *   G1  module      setInterpreter, the module name, initialiseModule, the
 *                   44 rows of the builtin table or the 40 accessor depths
 *                   (1 for bind, combine and apply, 2 for prepare and step,
 *                   0 for the others)
 *   G2  info        primitiveInfo (20 slots) and primitiveStatistics (22),
 *                   and the failure of each of their allocations, with
 *                   PrimErrNoMemory and with another code (R11)
 *   G3  arity       every primitive with one argument less and one more
 *   G4  connections open (flags, VFS names, NUL, surrogates, a missing
 *                   directory, a file), release, release-all, last error,
 *                   error string, connection info, limits, db-config,
 *                   heap limit
 *   G5  statements  prepare (tails and error offsets in characters for
 *                   Strings, bytes for ByteArrays, from:, NUL, info words),
 *                   statement info, bind of every class and its refusals,
 *                   the values of 3.11 (SmallFloat64 boundaries, exponent
 *                   896, LargeInteger byte order, text classes, invalid
 *                   UTF-8, strict and raw modes), step's contract, wideProto
 *                   (CS-M4), the pending row under a refusing allocator for
 *                   every n (no row lost or duplicated, NEED_GC, failures
 *                   with the allocator's code: R11), columns changed (CS-M2),
 *                   stale cursor, reset
 *   G6  backups     backup init and step, the destination refusal (-7),
 *                   blobs (ranges, exact classes, immutability), serialize
 *                   and deserialize
 *   G7  sessions    sessions, changesets, invert, combine, decode, apply
 *                   with policies and its log, forwarders one level down
 *                   (CS-m4)
 *   G8  text        UTF-8 encode and count
 *   G9  aliasing    R8 for every written object
 *   G10 random      random arguments for every primitive: an answer or a
 *                   contract failure, never a protocol error
 *   G11 callbacks   the image's blocks through the callback kit (Phase 2
 *                   SPEC 4.4, 4.5): the image's run: loop in C over the fake
 *                   VM's op objects; a connection without callbacks takes
 *                   the old path (no kit entry, the op untouched); values of
 *                   every kind both ways; DIRECTONLY; aggregates across batch
 *                   ends and a window function; collations; the authorizer
 *                   (and its denial without an op); the progress block;
 *                   nested statements with both deadlines; nested ops; the
 *                   two clocks (a 1-row timeout excludes a 200 ms block, the
 *                   slice counts wall time); R-K6 refusals; bad answers,
 *                   wrong and closed ops; NEED_GC and requests made again
 *                   under random allocation budgets; a collation abort
 *                   leaving a second statement running, in the sorter
 *                   (sqlite3_interrupt) and in a write (nothing commits);
 *                   no proxy call R-K2 forbids on an operation's stack
 *
 * A failing call must answer, allocate and store nothing, and leave every
 * argument as it was (the bodies are compared byte for byte); and it is run
 * a second time, which must fail the same way (R12).  The fake VM records a
 * protocol error for an answer given while a failure code is set (R11), a
 * store into an object the call did not make (but the one destination it
 * may write), and any call of a proxy function the glue must not use.
 * Prints "gluetest: N checks, M failures"; exits 1 on a failure.
 *
 *   gluetest [ROUNDS [DIR]]   random calls (default 20000); DIR for files
 */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "fakevm.h"
#include "slEngine.h"

typedef sqInt (*Primitive)(void);

/* name, arguments, accessor depth */
#define PRIMS(X) \
	X(BackupInit, 4, 0) X(BackupStep, 3, 0) X(Bind, 4, 1) X(BlobInfo, 2, 0) X(BlobOpen, 6, 0) X(BlobRead, 5, 0) \
	X(BlobWrite, 5, 0) X(ChangesetApply, 8, 1) X(ChangesetCombine, 2, 1) X(ChangesetDecode, 2, 0) \
	X(ChangesetInvert, 1, 0) X(ConnectionInfo, 1, 0) X(DbConfig, 3, 0) X(Deserialize, 4, 0) X(ErrorString, 1, 0) \
	X(Info, 0, 0) X(LastError, 1, 0) X(Open, 3, 0) X(Prepare, 6, 2) X(Release, 1, 0) X(ReleaseAll, 0, 0) \
	X(Reset, 2, 0) X(Serialize, 2, 0) X(SessionAttach, 2, 0) X(SessionChangeset, 2, 0) X(SessionConfig, 3, 0) \
	X(SessionCreate, 2, 0) X(SetHeapLimit, 1, 0) X(SetLimit, 3, 0) X(StatementInfo, 1, 0) X(Statistics, 0, 0) \
	X(Step, 6, 2) X(Utf8Count, 3, 0) X(Utf8Encode, 1, 0) \
	X(CreateFunction, 6, 0) X(CreateCollation, 3, 0) X(SetAuthorizer, 2, 0) X(SetProgress, 3, 0) \
	X(CallbackClose, 1, 0) X(CallbackInfo, 0, 0) X(CallbackResume, 2, 2)

#ifdef GLUE_BUILTIN
extern void *SQLitePlugin_exports[][3];
#else
extern const char *getModuleName(void);
extern sqInt initialiseModule(void);
extern sqInt shutdownModule(void);
extern sqInt setInterpreter(struct VirtualMachine *);
# define DECLARE(n, a, d) extern sqInt primitive##n(void); extern signed char primitive##n##AccessorDepth;
PRIMS(DECLARE)
#endif

#define VARIABLE(n, a, d) static Primitive p##n;
PRIMS(VARIABLE)

static struct { Primitive *p; const char *name; int nargs; int depth; } table[] = {
#define ROW(n, a, d) { &p##n, "primitive" #n, a, d },
	PRIMS(ROW)
};
#define NPRIMS ((int)(sizeof table / sizeof table[0]))

static long checks, failures;
static const char *section = "";

static void
failed(const char *format, ...)
{
	va_list args;

	if (++failures <= 80) {
		va_start(args, format);
		printf("%s FAILED: ", section);
		vprintf(format, args);
		printf("\n");
		va_end(args);
	}
}

#define CHECK(cond, ...) do { checks++; if (!(cond)) failed(__VA_ARGS__); } while (0)

static sqInt (*shutdown)(void);

/* A tiny reproducible generator (splitmix64) */
static uint64_t seed = 0x9E3779B97F4A7C15ull;

static uint64_t
next(void)
{
	uint64_t z = (seed += 0x9E3779B97F4A7C15ull);

	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	return z ^ (z >> 31);
}

static uint32_t
below(uint32_t n)
{
	return (uint32_t)(next() % n);
}


/*** Objects ***/

static sqInt
I(sqInt v)
{
	return fake_int(v);
}

static sqInt
bstr(const char *s)
{
	return fake_bytes(fakeByteString, s, strlen(s));
}

static sqInt
barray(const void *p, size_t n)
{
	return fake_bytes(fakeByteArray, p, n);
}

static sqInt
wstrU(const uint32_t *cp, size_t n)
{
	return fake_words(fakeWideString, cp, n);
}

/* A WideString of the Latin-1 characters of s */
static sqInt
wstr(const char *s)
{
	size_t n = strlen(s), i;
	sqInt oop = fake_new(fakeWideString, n);
	uint32_t *w = fake_body(oop);

	for (i = 0; i < n; i++) {
		w[i] = (unsigned char)s[i];
	}
	return oop;
}

static sqInt
words(size_t n)
{
	return fake_new(fakeWordArray, n);
}

static uint32_t *
W(sqInt oop)
{
	return fake_body(oop);
}

static sqInt
array(size_t n)
{
	return fake_new(fakeArray, n);
}

static sqInt
array2(sqInt a, sqInt b)
{
	sqInt o[2];

	o[0] = a;
	o[1] = b;
	return fake_array(fakeArray, o, 2);
}

static sqInt
wideProto(void)
{
	return fake_new(fakeWideString, 0);
}

/* The limits words of step and apply */
/* glue-2: words objects of n units that are not WordArrays (n is ignored for the BoxedFloat64, always
   2 words): the glue must refuse each as a word array, PrimErrBadArgument, even immutable (the
   class comes before the immutability) */
#define WRONG_WORDS 7
static const char *const wrongWordsNames[WRONG_WORDS] = { "a WideSymbol", "a WideString", "a Bitmap", "an IntegerArray",
	                                                        "a Float32Array", "a BoxedFloat64", "an immutable WideSymbol" };

static sqInt
wrongWords(int which, size_t n)
{
	static const sqInt *const classes[5] = { &fakeWideSymbol, &fakeWideString, &fakeBitmap, &fakeIntegerArray,
	                                         &fakeFloat32Array };
	sqInt oop;
	size_t i;

	if (which == 5) {
		return fake_boxed_float(1.0e295);
	}
	oop = fake_new(*classes[which == 6 ? 0 : which], n);
	for (i = 0; i < n; i++) {
		((uint32_t *)fake_body(oop))[i] = 'a' + (uint32_t)i % 26;
	}
	if (which == 6) {
		fake_set_immutable(oop, 1);
	}
	return oop;
}

static sqInt
limitsNew(uint32_t slice, uint32_t timeout, uint32_t mode, uint32_t execution)
{
	sqInt l = words(8);

	W(l)[1] = slice;
	W(l)[2] = timeout;
	W(l)[3] = mode;
	W(l)[4] = execution;
	return l;
}

/* Whether oop is a ByteString (or another class) holding s */
static int
isBytesOf(sqInt oop, sqInt cls, const void *s, size_t n)
{
	return fake_is_object(oop) && fake_class_of(oop) == cls && fake_size(oop) == n
	       && (n == 0 || memcmp(fake_body(oop), s, n) == 0);
}

static int
isString(sqInt oop, const char *s)
{
	return isBytesOf(oop, fakeByteString, s, strlen(s));
}

static int
isWide(sqInt oop, const uint32_t *cp, size_t n)
{
	return fake_is_object(oop) && fake_class_of(oop) == fakeWideString && fake_size(oop) == n
	       && (n == 0 || memcmp(fake_body(oop), cp, n * 4) == 0);
}

/* A snapshot of the bodies of some objects, compared after a failing call */
typedef struct {
	int n;
	sqInt oop[8];
	unsigned char *copy[8];
	size_t bytes[8];
} Snap;

static void
snap(Snap *s, int n, const sqInt *oops)
{
	int i;

	s->n = 0;
	for (i = 0; i < n && i < 8; i++) {
		if (!fake_is_object(oops[i]) || fake_format(oops[i]) < 9 || fake_format(oops[i]) == 24) {
			continue;
		}
		s->oop[s->n] = oops[i];
		s->bytes[s->n] = fake_body_bytes(oops[i]);
		s->copy[s->n] = malloc(s->bytes[s->n] + 1);
		memcpy(s->copy[s->n], fake_body(oops[i]), s->bytes[s->n]);
		s->n++;
	}
}

/* Whether nothing changed; frees the snapshot */
static int
unchanged(Snap *s)
{
	int i, same = 1;

	for (i = 0; i < s->n; i++) {
		if (memcmp(s->copy[i], fake_body(s->oop[i]), s->bytes[i]) != 0) {
			same = 0;
		}
		free(s->copy[i]);
	}
	s->n = 0;
	return same;
}

/* The slots of an Array, compared after a failing call too */
typedef struct {
	sqInt oop;
	size_t n;
	sqInt *slots;
} SlotSnap;

static void
slotSnap(SlotSnap *s, sqInt oop)
{
	size_t i;

	s->oop = oop;
	s->n = fake_is_object(oop) && fake_format(oop) == 2 ? fake_size(oop) : 0;
	s->slots = malloc((s->n + 1) * sizeof(sqInt));
	for (i = 0; i < s->n; i++) {
		s->slots[i] = fake_slot(oop, i);
	}
}

static int
slotsUnchanged(SlotSnap *s)
{
	size_t i;
	int same = 1;

	for (i = 0; i < s->n; i++) {
		if (fake_slot(s->oop, i) != s->slots[i]) {
			same = 0;
		}
	}
	free(s->slots);
	return same;
}


/*** Calls ***/

static FakeAnswer
callStore(Primitive p, int nargs, const sqInt *args, sqInt store)
{
	FakeAnswer a;

	fake_allow_store(store);
	a = fake_call(p, fakeNil, nargs, args);
	fake_allow_store(0);
	CHECK(a.protocolErrors == 0, "protocol error: %s", fake_last_error());
	return a;
}

static FakeAnswer
call(Primitive p, int nargs, const sqInt *args)
{
	return callStore(p, nargs, args, 0);
}

static sqInt
answerOf(Primitive p, int nargs, const sqInt *args)
{
	FakeAnswer a = call(p, nargs, args);

	CHECK(a.code == 0 && a.returned, "the call failed with %lld", (long long)a.code);
	return a.returned ? a.value : fakeNil;
}

static int64_t
intAnswer(Primitive p, int nargs, const sqInt *args)
{
	sqInt v = answerOf(p, nargs, args);

	CHECK(fake_is_int(v), "the answer is not a SmallInteger");
	return fake_is_int(v) ? fake_int_value(v) : -999999;
}

/* A failing call: it must answer, allocate and store nothing, change no
   argument (bodies and the slots of Arrays), and fail the same way a
   second time (R12); answers the failure code */
static sqInt
failureOf(Primitive p, int nargs, const sqInt *args)
{
	FakeAnswer a, b;
	Snap s;
	SlotSnap slots[8];
	int i, n = nargs < 8 ? nargs : 8, same = 1;

	snap(&s, nargs, args);
	for (i = 0; i < n; i++) {
		slotSnap(&slots[i], args[i]);
	}
	a = call(p, nargs, args);
	CHECK(!a.returned, "a failing call answered");
	CHECK(a.allocations == 0 && a.stores == 0, "a failing call made %d objects and %d stores", a.allocations,
	      a.stores);
	CHECK(unchanged(&s), "a failing call changed an argument");
	for (i = 0; i < n; i++) {
		same &= slotsUnchanged(&slots[i]);
	}
	CHECK(same, "a failing call changed the slots of an argument");
	b = call(p, nargs, args);
	CHECK(!b.returned && b.code == a.code, "run again (R12): %lld, then %lld", (long long)a.code, (long long)b.code);
	return a.code;
}

#define EXPECT_FAIL(p, n, args, code, what) do { \
	sqInt got_ = failureOf(p, n, args); \
	CHECK(got_ == (code), "%s: fails with %lld, not %d", what, (long long)got_, (int)(code)); \
} while (0)

#define EXPECT_INT(p, n, args, value, what) do { \
	int64_t got_ = intAnswer(p, n, args); \
	CHECK(got_ == (int64_t)(value), "%s: answers %lld, not %lld", what, (long long)got_, (long long)(value)); \
} while (0)

static int
isHandle(int64_t h)
{
	return h >= ((int64_t)1 << 56) && h < ((int64_t)1 << 60);
}

static int64_t
openDb(const char *path, int flags)
{
	sqInt a[3];

	a[0] = bstr(path);
	a[1] = I(flags);
	a[2] = fakeNil;
	return intAnswer(pOpen, 3, a);
}

static int64_t
memory(void)
{
	int64_t db = openDb(":memory:", 2);

	CHECK(isHandle(db), "open of :memory: answers %lld", (long long)db);
	return db;
}

static int
release(int64_t h)
{
	sqInt a[1];

	a[0] = I(h);
	return answerOf(pRelease, 1, a) == fakeTrueObject;
}

/* prepare with the info words of a */
static int64_t
prepareInfo(int64_t db, sqInt sql, sqInt from, sqInt info)
{
	sqInt a[6];

	a[0] = I(db);
	a[1] = sql;
	a[2] = I(from);
	a[3] = I(0);
	a[4] = I(10000);
	a[5] = info;
	return intAnswer(pPrepare, 6, a);
}

/* sql as UTF-8 (a ByteArray: the C strings of these tests are UTF-8) */
static int64_t
prepare(int64_t db, const char *sql)
{
	return prepareInfo(db, barray(sql, strlen(sql)), 0, words(8));
}

/* A step call into a new Array of max x ncols slots */
static FakeAnswer
stepInto(int64_t stmt, sqInt values, int max, sqInt limits, sqInt header, sqInt wide)
{
	sqInt a[6];

	a[0] = I(stmt);
	a[1] = values;
	a[2] = I(max);
	a[3] = limits;
	a[4] = header;
	a[5] = wide;
	return callStore(pStep, 6, a, values);
}

static int64_t
columns(int64_t stmt)
{
	return sl_statement_columns(stmt);
}

/* The rows of a statement (prepared), all of them, in values arrays of max
   rows: the last answer, the rows in *out (an Array, nil-free counted) */
static int64_t
stepAll(int64_t stmt, int max, uint32_t mode, sqInt *rows, size_t *count)
{
	sqInt all = array(4096), header = words(10);
	int64_t ncols = columns(stmt), status = 0;
	size_t n = 0;
	int calls = 0;

	for (;;) {
		sqInt values = array((size_t)(max * (ncols > 0 ? ncols : 1)));
		FakeAnswer f = stepInto(stmt, values, max, limitsNew(0, 10000, mode, 0), header, wideProto());
		uint32_t k, c;

		if (!f.returned) {
			status = -1000 - f.code;
			break;
		}
		status = fake_int_value(f.value);
		for (k = 0; k < W(header)[0]; k++) {
			for (c = 0; c < ncols; c++) {
				if (n < 4096) {
					fake_set_slot(all, n++, fake_slot(values, k * ncols + c));
				}
			}
		}
		if (status != 100 || ++calls > 10000) {
			break;
		}
	}
	if (rows) {
		*rows = all;
	}
	if (count) {
		*count = n;
	}
	return status;
}

/* Runs one statement to its end: the last status (101 for success) */
static int64_t
run(int64_t db, const char *sql)
{
	int64_t stmt = prepare(db, sql), status;

	if (!isHandle(stmt)) {
		return stmt;
	}
	status = stepAll(stmt, 16, 0, NULL, NULL);
	release(stmt);
	return status;
}

#define RUN(db, sql) do { int64_t s_ = run(db, sql); CHECK(s_ == 101, "%s answers %lld", sql, (long long)s_); } while (0)

/* The first value of the first row of sql */
static sqInt
value1(int64_t db, const char *sql, uint32_t mode)
{
	int64_t stmt = prepare(db, sql);
	sqInt rows = fakeNil;
	size_t n = 0;

	if (!isHandle(stmt)) {
		return fakeNil;
	}
	stepAll(stmt, 16, mode, &rows, &n);
	release(stmt);
	return n ? fake_slot(rows, 0) : fakeNil;
}

/* Binds a values Array: the answer; info words in *info */
static int64_t
bindWith(int64_t stmt, sqInt values, sqInt kinds, sqInt info)
{
	sqInt a[4];

	a[0] = I(stmt);
	a[1] = values;
	a[2] = kinds;
	a[3] = info;
	return intAnswer(pBind, 4, a);
}

/* SELECT ? with one parameter: the value read back */
static sqInt
roundTrip(int64_t db, sqInt value)
{
	int64_t stmt = prepare(db, "SELECT ?");
	sqInt one[1], rows = fakeNil;
	size_t n = 0;
	int64_t rc;

	one[0] = value;
	rc = bindWith(stmt, fake_array(fakeArray, one, 1), fakeNil, words(2));
	CHECK(rc == 0, "bind answers %lld", (long long)rc);
	stepAll(stmt, 4, 0, &rows, &n);
	release(stmt);
	return n ? fake_slot(rows, 0) : fakeNil;
}


/*** G1 module ***/

static void
checkModule(struct VirtualMachine *vm)
{
	const char *(*name)(void);
	sqInt (*init)(void), (*setInterp)(struct VirtualMachine *);

	section = "G1 module";
#ifdef GLUE_BUILTIN
	{
		int rows, i;

		for (rows = 0; SQLitePlugin_exports[rows][1]; rows++) {
			CHECK(strcmp(SQLitePlugin_exports[rows][0], "SQLitePlugin") == 0, "row %d: module %s", rows,
			      (const char *)SQLitePlugin_exports[rows][0]);
		}
		CHECK(rows == 45, "%d rows in SQLitePlugin_exports, not 45", rows);
		for (i = 0; i < NPRIMS; i++) {
			*table[i].p = NULL;
			for (rows = 0; SQLitePlugin_exports[rows][1]; rows++) {
				const char *row = SQLitePlugin_exports[rows][1];

				if (strcmp(row, table[i].name) == 0) {
					*table[i].p = (Primitive)SQLitePlugin_exports[rows][2];
					CHECK(row[strlen(row) + 1] == table[i].depth, "%s: accessor depth %d in the table, not %d",
					      table[i].name, row[strlen(row) + 1], table[i].depth);
				}
			}
			CHECK(*table[i].p != NULL, "%s is not in the table", table[i].name);
		}
		name = NULL;
		init = NULL;
		setInterp = NULL;
		shutdown = NULL;
		for (rows = 0; SQLitePlugin_exports[rows][1]; rows++) {
			const char *row = SQLitePlugin_exports[rows][1];

			if (strcmp(row, "getModuleName") == 0) name = (const char *(*)(void))SQLitePlugin_exports[rows][2];
			if (strcmp(row, "initialiseModule") == 0) init = (sqInt (*)(void))SQLitePlugin_exports[rows][2];
			if (strcmp(row, "setInterpreter") == 0) setInterp = (sqInt (*)(struct VirtualMachine *))SQLitePlugin_exports[rows][2];
			if (strcmp(row, "shutdownModule") == 0) shutdown = (sqInt (*)(void))SQLitePlugin_exports[rows][2];
		}
		if (!(name && init && setInterp && shutdown)) {
			printf("gluetest: a module function is missing from the table\n");
			exit(1);
		}
		for (i = 0; i < NPRIMS; i++) {
			if (!*table[i].p) {
				printf("gluetest: cannot go on\n");
				exit(1);
			}
		}
		CHECK(strcmp(name(), "SQLitePlugin (i)") == 0, "module name %s", name());
	}
#else
	name = getModuleName;
	init = initialiseModule;
	setInterp = setInterpreter;
	shutdown = shutdownModule;
# define ASSIGN(n, a, d) p##n = primitive##n; \
	CHECK(primitive##n##AccessorDepth == d, "primitive" #n "AccessorDepth is %d, not %d", primitive##n##AccessorDepth, d);
	PRIMS(ASSIGN)
	CHECK(strcmp(name(), "SQLitePlugin (e)") == 0, "module name %s", name());
#endif
	CHECK(NPRIMS == 41, "%d primitives", NPRIMS);
	CHECK(setInterp(vm) == 1, "setInterpreter refuses the proxy");
	CHECK(init() == 1, "initialiseModule");
}


/*** G2 info ***/

/* Every allocation of a call refused in turn, with code: the call fails
   with code, answers nothing (R11) */
static void
everyAllocationFails(Primitive p, int nargs, const sqInt *args, const char *what)
{
	FakeAnswer full = call(p, nargs, args);
	int n;

	for (n = 0; n < full.allocations; n++) {
		sqInt codes[2] = { PrimErrNoMemory, PrimErrBadReceiver };
		int c;

		for (c = 0; c < 2; c++) {
			FakeAnswer f;

			fake_set_budget(n, codes[c]);
			f = call(p, nargs, args);
			fake_set_budget(-1, PrimErrNoMemory);
			CHECK(!f.returned && f.code == codes[c], "%s with allocation %d refused (%lld): answered %d, code %lld",
			      what, n, (long long)codes[c], f.returned, (long long)f.code);
		}
	}
}

static void
checkInfo(void)
{
	sqInt info, stats, options, caps;
	size_t i;
	int found = 0;

	section = "G2 info";
	info = answerOf(pInfo, 0, NULL);
	CHECK(fake_class_of(info) == fakeArray && fake_size(info) == 20, "info is an Array of 20");
	CHECK(fake_int_value(fake_slot(info, 0)) == SL_PROTOCOL, "protocol");
	CHECK(isString(fake_slot(info, 1), "SQLitePlugin 1.0"), "plugin version");
	CHECK(isString(fake_slot(info, 2), "3.54.1"), "SQLite version");
	CHECK(fake_class_of(fake_slot(info, 3)) == fakeByteString && fake_size(fake_slot(info, 3)) > 60, "source id");
	CHECK(isString(fake_slot(info, 4), "native"), "platform");
	CHECK(isString(fake_slot(info, 5), "native"), "host");
	CHECK(isString(fake_slot(info, 6), "durable"), "persistence");
	CHECK(fake_int_value(fake_slot(info, 7)) == 0, "threadsafe 0");
	options = fake_slot(info, 8);
	for (i = 0; i < fake_size(options); i++) {
		sqInt o = fake_slot(options, i);

		found += isString(o, "THREADSAFE=0") || isString(o, "ENABLE_FTS5") || isString(o, "ENABLE_RTREE")
		         || isString(o, "ENABLE_MATH_FUNCTIONS") || isString(o, "ENABLE_SESSION");
	}
	CHECK(found == 5, "%d of the 5 compile options", found);
	CHECK(fake_int_value(fake_slot(info, 9)) == 1000 && fake_int_value(fake_slot(info, 10)) == 256
	      && fake_int_value(fake_slot(info, 11)) == 4096 && fake_int_value(fake_slot(info, 12)) == (1 << 20)
	      && fake_int_value(fake_slot(info, 13)) == 50, "batch defaults");
	CHECK(fake_int_value(fake_slot(info, 14)) == ((sqInt)1 << 30), "heap cap");
	caps = fake_slot(info, 16);
	CHECK(fake_size(caps) == 14 && fake_int_value(fake_slot(caps, 8)) == 200, "LIKE cap 200");
	CHECK(fake_int_value(fake_slot(fake_slot(info, 17), 7)) == 0, "ATTACHED 0 at open");
	CHECK(fake_int_value(fake_slot(info, 18)) == (1 << 20), "maximum handles");
	CHECK(isString(fake_slot(info, 19), "unix"), "default VFS");
	everyAllocationFails(pInfo, 0, NULL, "info");

	stats = answerOf(pStatistics, 0, NULL);
	CHECK(fake_class_of(stats) == fakeArray && fake_size(stats) == 22, "statistics is an Array of 22");
	for (i = 0; i < 22; i++) {
		CHECK(fake_is_int(fake_slot(stats, i)) && fake_int_value(fake_slot(stats, i)) >= 0, "statistics slot %zu", i);
	}
	everyAllocationFails(pStatistics, 0, NULL, "statistics");
}


/*** G3 arity ***/

static void
checkArity(void)
{
	sqInt a[12];
	int i, k;

	section = "G3 arity";
	for (k = 0; k < 12; k++) {
		a[k] = fakeNil;
	}
	for (i = 0; i < NPRIMS; i++) {
		if (table[i].nargs > 0) {
			EXPECT_FAIL(*table[i].p, table[i].nargs - 1, a, PrimErrBadNumArgs, table[i].name);
		}
		/* the callback-capable ones (depth 2) take one more: the op (DC-7) */
		EXPECT_FAIL(*table[i].p, table[i].nargs + (table[i].depth == 2 ? 2 : 1), a, PrimErrBadNumArgs, table[i].name);
	}
}


/*** G4 connections ***/

static const char *dir = ".";

static void
checkConnections(void)
{
	sqInt a[3], r;
	int64_t db, db2, stmt;
	char path[4096];
	uint32_t surrogate[3] = { 'a', 0xD800, 'b' };

	section = "G4 open";
	db = memory();
	CHECK(release(db), "release of a connection");
	CHECK(!release(db), "release again");
	a[0] = bstr("x");
	EXPECT_FAIL(pRelease, 1, a, PrimErrBadArgument, "release of a String");
	a[0] = I(-5);
	CHECK(answerOf(pRelease, 1, a) == fakeFalseObject, "release of -5");

	a[0] = bstr(":memory:");
	a[1] = I(2);
	a[2] = bstr("memdb");
	db = intAnswer(pOpen, 3, a);
	CHECK(isHandle(db), "open with vfs memdb");
	release(db);
	a[2] = bstr("unix-none");
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "vfs unix-none");
	a[2] = I(3);
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "vfs 3");
	a[2] = fakeNil;
	a[1] = I(32);
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "flag 32");
	a[1] = I(3);
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "read-only with create");
	a[1] = I(-1);
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "flags -1");
	a[1] = bstr("2");
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "flags a String");
	a[1] = I(2);
	a[0] = fake_bytes(fakeByteString, ":mem\0ory:", 9);
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "a path with a NUL");
	a[0] = fake_array(fakeArray, NULL, 0);
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "a path that is an Array");
	a[0] = fake_compiled_method(8);
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "a CompiledMethod path");
	a[0] = fake_forwarder();
	EXPECT_FAIL(pOpen, 3, a, PrimErrBadArgument, "a forwarder path");
	a[0] = wstrU(surrogate, 3);
	EXPECT_INT(pOpen, 3, a, SL_BAD_VALUE, "a path with a surrogate");
	snprintf(path, sizeof path, "%s/no/such/dir/x.db", dir);
	a[0] = bstr(path);
	EXPECT_INT(pOpen, 3, a, 14, "a missing directory: CANTOPEN");
	a[0] = bstr("file:glue-uri.db?vfs=unix-none");
	a[1] = I(2 | 4);
	EXPECT_INT(pOpen, 3, a, SL_BAD_VALUE, "a URI with vfs=unix-none");


	section = "G4 file";
	{
		char latin[4096], utf8[4096];

		snprintf(latin, sizeof latin, "%s/glue-\xe0.db", dir);   /* a Latin-1 name: its file has the UTF-8 one */
		snprintf(utf8, sizeof utf8, "%s/glue-\xc3\xa0.db", dir);
		unlink(utf8);
		db = openDb(latin, 2);
		CHECK(isHandle(db), "open of a file with a Latin-1 name");
		RUN(db, "CREATE TABLE t(i INTEGER, s TEXT)");
		CHECK(access(utf8, F_OK) == 0, "the file has the UTF-8 name");
		a[0] = I(db);
		r = answerOf(pConnectionInfo, 1, a);
		CHECK(fake_class_of(r) == fakeArray && fake_size(r) == 12, "connection info is an Array of 12");
		CHECK(fake_slot(r, 3) == fakeTrueObject, "autocommit true");
		{
			sqInt name = fake_slot(r, 6);
			size_t n = fake_size(name);

			CHECK(fake_class_of(name) == fakeByteString && n >= 9
			      && memcmp((char *)fake_body(name) + n - 9, "glue-\xe0.db", 9) == 0, "the file name, decoded to Latin-1");
		}
		everyAllocationFails(pConnectionInfo, 1, a, "connection info");
		release(db);
		unlink(utf8);
	}

	section = "G4 errors";
	db = memory();
	stmt = prepare(db, "SELECT nocol FROM sqlite_schema");
	CHECK(stmt == 1, "prepare of a missing column answers %lld", (long long)stmt);
	a[0] = I(db);
	r = answerOf(pLastError, 1, a);
	CHECK(fake_size(r) == 4 && fake_int_value(fake_slot(r, 0)) == 1 && fake_int_value(fake_slot(r, 1)) == 1
	      && isString(fake_slot(r, 2), "no such column: nocol") && fake_int_value(fake_slot(r, 3)) == 7, "last error");
	everyAllocationFails(pLastError, 1, a, "last error");
	a[0] = I(5);
	r = answerOf(pErrorString, 1, a);
	CHECK(isString(r, "database is locked"), "errstr(5)");
	a[0] = I((sqInt)1 << 32);
	EXPECT_FAIL(pErrorString, 1, a, PrimErrBadArgument, "errstr(2^32)");
	a[0] = bstr("5");
	EXPECT_FAIL(pErrorString, 1, a, PrimErrBadArgument, "errstr of a String");
	a[0] = I(db + 1);
	EXPECT_FAIL(pLastError, 1, a, PrimErrNotFound, "last error of a forged handle");
	a[0] = I(42);
	EXPECT_FAIL(pLastError, 1, a, PrimErrBadArgument, "last error of 42 (not a handle)");
	a[0] = bstr("db");
	EXPECT_FAIL(pLastError, 1, a, PrimErrBadArgument, "last error of a String");

	section = "G4 limits";
	a[0] = I(db);
	a[1] = I(SL_LIMIT_LIKE_PATTERN_LENGTH);
	a[2] = I(-1);
	EXPECT_INT(pSetLimit, 3, a, 200, "LIKE limit query");
	a[2] = I(((sqInt)1 << 32) + 5);
	EXPECT_INT(pSetLimit, 3, a, 200, "LIKE limit 2^32 + 5");
	a[2] = I(-1);
	EXPECT_INT(pSetLimit, 3, a, 200, "the LIKE limit stays at its cap");
	a[1] = I(14);
	EXPECT_FAIL(pSetLimit, 3, a, PrimErrBadArgument, "limit index 14");
	a[1] = I(SL_LIMIT_PARSER_DEPTH);
	a[2] = I(100);
	intAnswer(pSetLimit, 3, a);
	a[2] = I(-1);
	EXPECT_INT(pSetLimit, 3, a, 100, "PARSER_DEPTH 100 read back");
	a[2] = bstr("1");
	EXPECT_FAIL(pSetLimit, 3, a, PrimErrBadArgument, "limit value a String");
	a[1] = I(SL_CONFIG_DEFENSIVE);
	a[2] = I(-1);
	EXPECT_INT(pDbConfig, 3, a, 1, "DEFENSIVE 1");
	a[1] = I(SL_CONFIG_FP_DIGITS);
	a[2] = I(3);
	EXPECT_FAIL(pDbConfig, 3, a, PrimErrBadArgument, "FP_DIGITS 3");
	a[2] = I(24);
	EXPECT_FAIL(pDbConfig, 3, a, PrimErrBadArgument, "FP_DIGITS 24");
	a[2] = I(-1);
	EXPECT_INT(pDbConfig, 3, a, 17, "FP_DIGITS 17");
	a[1] = I(10);
	EXPECT_FAIL(pDbConfig, 3, a, PrimErrBadArgument, "db-config option 10");
	/* docs-api-6: option 9 ALLOW_ATTACH (0..10) is the only switch; the ATTACHED limit stays under it */
	a[1] = I(SL_CONFIG_ALLOW_ATTACH);
	a[2] = I(11);
	EXPECT_FAIL(pDbConfig, 3, a, PrimErrBadArgument, "ALLOW_ATTACH 11");
	a[1] = I(SL_LIMIT_ATTACHED);
	a[2] = I(5);
	EXPECT_INT(pSetLimit, 3, a, 0, "ATTACHED 5 without a grant");
	a[2] = I(-1);
	EXPECT_INT(pSetLimit, 3, a, 0, "ATTACHED stays 0 without a grant");
	a[1] = I(SL_CONFIG_ALLOW_ATTACH);
	a[2] = I(2);
	EXPECT_INT(pDbConfig, 3, a, 2, "ALLOW_ATTACH 2");
	a[1] = I(SL_LIMIT_ATTACHED);
	a[2] = I(5);
	EXPECT_INT(pSetLimit, 3, a, 2, "ATTACHED 5 under the grant 2");
	a[2] = I(-1);
	EXPECT_INT(pSetLimit, 3, a, 2, "ATTACHED clamped to the grant 2");
	a[1] = I(SL_CONFIG_ENABLE_ATTACH_WRITE);
	EXPECT_INT(pDbConfig, 3, a, 1, "the grant turned ATTACH_WRITE on");
	a[1] = I(SL_CONFIG_ALLOW_ATTACH);
	a[2] = I(0);
	EXPECT_INT(pDbConfig, 3, a, 0, "ALLOW_ATTACH 0");
	a[1] = I(SL_LIMIT_ATTACHED);
	a[2] = I(-1);
	EXPECT_INT(pSetLimit, 3, a, 0, "ATTACHED 0 again");
	a[0] = I(-1);
	EXPECT_FAIL(pSetHeapLimit, 1, a, PrimErrBadArgument, "heap limit -1");
	a[0] = I(8 << 20);
	EXPECT_INT(pSetHeapLimit, 1, a, (sqInt)1 << 30, "heap limit 8 MiB answers the cap");
	a[0] = I(0);
	EXPECT_INT(pSetHeapLimit, 1, a, 8 << 20, "heap limit 0 answers 8 MiB");
	a[0] = fake_large((const uint8_t *)"\0\0\0\0\0\0\0\x10", 8, 0);
	EXPECT_FAIL(pSetHeapLimit, 1, a, PrimErrBadArgument, "heap limit a LargeInteger");

	section = "G4 release-all";
	db2 = memory();
	stmt = prepare(db2, "SELECT 1");
	CHECK(isHandle(stmt), "a statement");
	EXPECT_INT(pReleaseAll, 0, NULL, 2, "release-all closes 2 connections");
	a[0] = I(stmt);
	EXPECT_FAIL(pStatementInfo, 1, a, PrimErrNotFound, "a statement after release-all");
	a[0] = I(db);
	EXPECT_FAIL(pConnectionInfo, 1, a, PrimErrNotFound, "a connection after release-all");
	CHECK(!release(db2), "release after release-all");
}


/*** G5 statements ***/

static void
checkPrepare(void)
{
	int64_t db = memory(), stmt;
	sqInt info = words(8), a[6], r;
	uint32_t wide[40];
	const char *script = "SELECT '\xe9\xe0'; SELECT nocol FROM t";
	size_t k, n;

	section = "G5 prepare";
	RUN(db, "CREATE TABLE t(i INTEGER PRIMARY KEY, s TEXT, b BLOB, r REAL)");
	stmt = prepareInfo(db, bstr("SELECT i, s FROM t WHERE i = ?1 AND s = :s; SELECT 2"), 0, info);
	CHECK(isHandle(stmt), "prepare answers a handle");
	CHECK(W(info)[0] == 43 && W(info)[1] == 0xFFFFFFFFu && W(info)[2] == 2 && W(info)[3] == 2 && W(info)[4] == 1
	      && W(info)[5] == 0 && W(info)[6] == 0 && W(info)[7] == 0, "info words %u %u %u %u %u", W(info)[0],
	      W(info)[1], W(info)[2], W(info)[3], W(info)[4]);
	a[0] = I(stmt);
	r = answerOf(pStatementInfo, 1, a);
	CHECK(fake_size(r) == 7 && fake_class_of(fake_slot(r, 0)) == fakeByteString
	      && memcmp(fake_body(fake_slot(r, 0)), "SELECT i, s FROM t WHERE i = ?1 AND s = :s", 42) == 0, "sqlite3_sql");
	CHECK(fake_class_of(fake_slot(r, 1)) == fakeByteString
	      && memcmp(fake_body(fake_slot(r, 1)), "SELECT i, s FROM t WHERE i = NULL AND s = NULL", 46) == 0,
	      "expanded SQL");
	CHECK(isString(fake_slot(fake_slot(r, 2), 0), "i") && isString(fake_slot(fake_slot(r, 2), 1), "s"), "column names");
	CHECK(isString(fake_slot(fake_slot(r, 3), 0), "INTEGER") && isString(fake_slot(fake_slot(r, 3), 1), "TEXT"),
	      "declared types");
	CHECK(isString(fake_slot(fake_slot(r, 4), 0), "?1") && isString(fake_slot(fake_slot(r, 4), 1), ":s"),
	      "parameter names");
	CHECK(fake_slot(r, 5) == fakeFalseObject && fake_slot(r, 6) == fakeTrueObject, "busy false, read-only true");
	everyAllocationFails(pStatementInfo, 1, a, "statement info");
	release(stmt);
	stmt = prepare(db, "SELECT 1 + 1 AS \xe4\xb8\xad, ?");
	a[0] = I(stmt);
	r = answerOf(pStatementInfo, 1, a);
	CHECK(isBytesOf(fake_slot(fake_slot(r, 2), 0), fakeByteArray, "\xe4\xb8\xad", 3),
	      "a column name above Latin-1 is a ByteArray of UTF-8");
	CHECK(fake_slot(fake_slot(r, 3), 0) == fakeNil, "an expression has no declared type");
	CHECK(fake_slot(fake_slot(r, 4), 0) == fakeNil, "an anonymous parameter has no name");
	release(stmt);

	/* tails and error offsets in characters for Strings */
	stmt = prepareInfo(db, bstr(script), 0, info);
	CHECK(isHandle(stmt) && W(info)[0] == 12, "Latin-1 script: tail %u, not 12 characters", W(info)[0]);
	release(stmt);
	n = strlen(script);
	for (k = 0; k < n; k++) {
		wide[k] = (unsigned char)script[k];
	}
	wide[8] = 0x4E2D;      /* the first character of the literal above Latin-1 */
	stmt = prepareInfo(db, wstrU(wide, n), 0, info);
	CHECK(isHandle(stmt) && W(info)[0] == 12, "WideString script: tail %u, not 12 characters", W(info)[0]);
	release(stmt);
	a[0] = I(db);
	a[1] = wstrU(wide + 13, n - 13);
	a[2] = I(0);
	a[3] = I(0);
	a[4] = I(0);
	a[5] = info;
	EXPECT_INT(pPrepare, 6, a, 1, "SELECT nocol");
	CHECK(W(info)[1] == 7 && W(info)[0] == n - 13, "error offset %u (7), tail %u", W(info)[1], W(info)[0]);
	{
		static const char sql[] = "SELECT '\xe9\xe9', nocol FROM t";
		sqInt b = barray("SELECT '\xc3\xa9\xc3\xa9', nocol FROM t", strlen(sql) + 2);

		a[1] = bstr(sql);
		EXPECT_INT(pPrepare, 6, a, 1, "Latin-1 SELECT nocol");
		CHECK(W(info)[1] == 13, "Latin-1: error offset %u, not 13 characters", W(info)[1]);
		a[1] = b;
		EXPECT_INT(pPrepare, 6, a, 1, "UTF-8 SELECT nocol");
		CHECK(W(info)[1] == 15, "ByteArray: error offset %u, not 15 bytes", W(info)[1]);
	}
	/* from: for ByteArrays only */
	{
		static const char two[] = "SELECT 1; SELECT 'x\xc3\xa9'";
		sqInt b = barray(two, strlen(two));

		a[1] = b;
		a[2] = I(9);
		stmt = intAnswer(pPrepare, 6, a);
		CHECK(isHandle(stmt) && W(info)[0] == strlen(two), "from 9: tail %u", W(info)[0]);
		release(stmt);
		a[2] = I((sqInt)strlen(two));
		EXPECT_INT(pPrepare, 6, a, 0, "from the end: no statement");
		a[2] = I((sqInt)strlen(two) + 1);
		EXPECT_FAIL(pPrepare, 6, a, PrimErrBadIndex, "from past the end");
		a[2] = I(-1);
		EXPECT_FAIL(pPrepare, 6, a, PrimErrBadIndex, "from -1");
		a[1] = bstr(two);
		a[2] = I(9);
		EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "from 9 in a String");
		a[2] = I(0);
	}
	a[1] = bstr("-- just a comment");
	EXPECT_INT(pPrepare, 6, a, 0, "a comment: nothing to run");
	CHECK(W(info)[0] == 17, "its tail is the end");
	/* refusals */
	a[1] = fake_bytes(fakeByteString, "SELECT 1;\0 SELECT 2", 19);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "SQL with a NUL (CS-M14)");
	a[1] = barray("SELECT\0 1", 9);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "a ByteArray with a NUL");
	wide[0] = 0;
	a[1] = wstrU(wide, 4);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "a WideString with Character value: 0");
	{
		uint32_t bad[10] = { 'S', 'E', 'L', 'E', 'C', 'T', ' ', '\'', 0xDC00, '\'' };

		a[1] = wstrU(bad, 10);
		EXPECT_INT(pPrepare, 6, a, SL_BAD_VALUE, "a WideString with a surrogate");
	}
	a[1] = bstr("SELECT 1");
	a[3] = I(8);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "prepare flag 8");
	a[3] = I(0);
	a[4] = I(-1);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "timeout -1");
	a[4] = I(0);
	a[5] = words(7);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "info of 7 words");
	a[5] = fake_new(fakeByteArray, 32);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "info a ByteArray");
	a[5] = words(8);
	fake_set_immutable(a[5], 1);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrNoModification, "info immutable");
	{
		int k;

		for (k = 0; k < WRONG_WORDS; k++) {
			a[5] = wrongWords(k, 8);
			EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, wrongWordsNames[k]);
		}
	}
	a[1] = wstr("SELECT 1");
	a[5] = a[1];
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "info is the SQL (R8)");
	a[1] = fake_new(fakeLargePositiveInteger, 8);
	a[5] = info;
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "SQL a LargePositiveInteger");
	a[1] = fake_boxed_float(1.5);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "SQL a BoxedFloat64");
	a[1] = bstr("SELECT 1");
	a[0] = I(db | ((int64_t)1 << 57));
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "a statement-kind handle as the connection");
	a[0] = I(db);
	a[5] = fake_words(fakeWordArray, NULL, 0);
	a[1] = bstr("SELECT 1");
	fake_set_immutable(a[5], 1);
	EXPECT_FAIL(pPrepare, 6, a, PrimErrNoModification, "immutability before size");
	release(db);
}

/* Every value class of SPEC 3.11, through binds and literals */
static void
checkValues(void)
{
	int64_t db = memory();
	sqInt v;
	uint8_t digits[9];
	double d;
	uint32_t cjk[2] = { 0x4E2D, 0x6587 }, bad[4] = { 0xFFFD, 0xFFFD, 'a', 0xFFFD };

	section = "G5 values";
	v = value1(db, "SELECT 1152921504606846975", 0);
	CHECK(fake_is_int(v) && fake_int_value(v) == ((sqInt)1 << 60) - 1, "2^60 - 1 is a SmallInteger");
	v = value1(db, "SELECT -1152921504606846976", 0);
	CHECK(fake_is_int(v) && fake_int_value(v) == -((sqInt)1 << 60), "-2^60 is a SmallInteger");
	v = value1(db, "SELECT 1152921504606846976", 0);
	CHECK(isBytesOf(v, fakeLargePositiveInteger, "\0\0\0\0\0\0\0\x10", 8), "2^60: a LargePositiveInteger, little-endian");
	v = value1(db, "SELECT 9223372036854775807", 0);
	CHECK(isBytesOf(v, fakeLargePositiveInteger, "\xff\xff\xff\xff\xff\xff\xff\x7f", 8), "INT64_MAX");
	v = value1(db, "SELECT -9223372036854775808", 0);
	CHECK(isBytesOf(v, fakeLargeNegativeInteger, "\0\0\0\0\0\0\0\x80", 8), "INT64_MIN: magnitude 2^63");
	v = value1(db, "SELECT -1152921504606846977", 0);
	CHECK(isBytesOf(v, fakeLargeNegativeInteger, "\x01\0\0\0\0\0\0\x10", 8), "-(2^60 + 1)");

	v = value1(db, "SELECT 1.5", 0);
	CHECK((v & 7) == 4 && fake_float_value(v) == 1.5, "1.5 is a SmallFloat64");
	v = value1(db, "SELECT 1e300", 0);
	CHECK(fake_class_of(v) == fakeBoxedFloat && fake_float_value(v) == 1e300, "1e300 is a BoxedFloat64");
	v = value1(db, "SELECT 9e999", 0);
	CHECK(fake_class_of(v) == fakeBoxedFloat && fake_float_value(v) == HUGE_VAL, "Inf is a BoxedFloat64");
	v = value1(db, "SELECT -0.0", 0);
	CHECK((v & 7) == 4, "-0.0 is a SmallFloat64");
	/* the exponent window's edges, bound and read back (CS-m2) */
	d = ldexp(1.5, -127);        /* exponent 896, a non-zero mantissa: immediate */
	v = roundTrip(db, fake_boxed_float(d));
	CHECK((v & 7) == 4 && fake_float_value(v) == d, "exponent 896 with a mantissa is a SmallFloat64");
	d = ldexp(1.0, -127);        /* exponent 896, a zero mantissa: boxed */
	v = roundTrip(db, fake_boxed_float(d));
	CHECK(fake_class_of(v) == fakeBoxedFloat && fake_float_value(v) == d, "2^-127 is a BoxedFloat64");
	d = ldexp(1.9, 128);         /* exponent 1151: immediate */
	v = roundTrip(db, fake_boxed_float(d));
	CHECK((v & 7) == 4 && fake_float_value(v) == d, "exponent 1151 is a SmallFloat64");
	d = ldexp(1.0, 129);         /* exponent 1152: boxed */
	v = roundTrip(db, fake_boxed_float(d));
	CHECK(fake_class_of(v) == fakeBoxedFloat && fake_float_value(v) == d, "2^129 is a BoxedFloat64");
	d = 5e-324;
	v = roundTrip(db, fake_boxed_float(d));
	CHECK(fake_class_of(v) == fakeBoxedFloat && fake_float_value(v) == d, "a denormal is a BoxedFloat64");

	v = value1(db, "SELECT 'abc'", 0);
	CHECK(isString(v, "abc"), "ASCII text");
	v = value1(db, "SELECT 'a\xc3\xa9'", 0);
	CHECK(isString(v, "a\xe9"), "Latin-1 text decoded");
	v = value1(db, "SELECT '\xe4\xb8\xad\xe6\x96\x87'", 0);
	CHECK(isWide(v, cjk, 2), "CJK text is a WideString");
	v = value1(db, "SELECT CAST(x'C080' AS TEXT) || 'a' || CAST(x'FF' AS TEXT)", 0);
	CHECK(isWide(v, bad, 4), "invalid UTF-8: U+FFFD per byte");
	v = value1(db, "SELECT CAST(x'C080' AS TEXT)", 2);
	CHECK(isBytesOf(v, fakeByteArray, "\xc0\x80", 2), "raw mode: the bytes");
	v = value1(db, "SELECT 'a' || char(0) || 'b'", 0);
	CHECK(isBytesOf(v, fakeByteString, "a\0b", 3), "text with a NUL keeps its length");
	v = value1(db, "SELECT x'00ff10'", 0);
	CHECK(isBytesOf(v, fakeByteArray, "\0\xff\x10", 3), "a blob");
	v = value1(db, "SELECT x''", 0);
	CHECK(isBytesOf(v, fakeByteArray, "", 0), "an empty blob");
	v = value1(db, "SELECT NULL", 0);
	CHECK(v == fakeNil, "NULL is nil");
	v = value1(db, "SELECT char(55296)", 0);
	CHECK(fake_class_of(v) == fakeWideString && fake_size(v) == 3, "char(55296): three U+FFFD");

	section = "G5 binds";
	v = roundTrip(db, fakeTrueObject);
	CHECK(fake_is_int(v) && fake_int_value(v) == 1, "true binds 1");
	v = roundTrip(db, fakeNil);
	CHECK(v == fakeNil, "nil binds NULL");
	memcpy(digits, "\xff\xff\xff\xff\xff\xff\xff\x7f\0", 9);
	v = roundTrip(db, fake_large(digits, 9, 0));
	CHECK(isBytesOf(v, fakeLargePositiveInteger, digits, 8), "INT64_MAX in 9 bytes binds");
	memcpy(digits, "\0\0\0\0\0\0\0\x80", 8);
	v = roundTrip(db, fake_large(digits, 8, 1));
	CHECK(isBytesOf(v, fakeLargeNegativeInteger, digits, 8), "INT64_MIN binds");
	v = roundTrip(db, wstrU(cjk, 2));
	CHECK(isWide(v, cjk, 2), "a WideString binds");
	v = roundTrip(db, bstr("\xe9t\xe9"));
	CHECK(isString(v, "\xe9t\xe9"), "a Latin-1 ByteString binds");
	v = roundTrip(db, fake_bytes(fakeByteSymbol, "sym", 3));
	CHECK(isString(v, "sym"), "a ByteSymbol binds");
	v = roundTrip(db, barray("\x01\x02", 2));
	CHECK(isBytesOf(v, fakeByteArray, "\x01\x02", 2), "a ByteArray binds a blob");
	v = roundTrip(db, fake_small_float(-2.5));
	CHECK((v & 7) == 4 && fake_float_value(v) == -2.5, "a SmallFloat64 binds");
	release(db);
}

static void
checkBind(void)
{
	int64_t db = memory(), stmt;
	sqInt a[4], info = words(2), vals[3], kinds;
	uint8_t big[8] = { 0, 0, 0, 0, 0, 0, 0, 0x80 }, nine[9] = { 1, 0, 0, 0, 0, 0, 0, 0, 1 };
	uint32_t surrogate[1] = { 0xDFFF };

	section = "G5 bind";
	stmt = prepare(db, "SELECT ?, ?, ?");
	a[0] = I(stmt);
	a[2] = fakeNil;
	a[3] = info;
	vals[0] = I(1);
	vals[1] = bstr("x");
	vals[2] = fakeNil;
	a[1] = fake_array(fakeArray, vals, 3);
	EXPECT_INT(pBind, 4, a, 0, "bind of 3");
	CHECK(W(info)[0] == 0 && W(info)[1] == 0, "info 0 0");
	vals[1] = fake_large(big, 8, 0);
	a[1] = fake_array(fakeArray, vals, 3);
	EXPECT_INT(pBind, 4, a, SL_BAD_VALUE, "2^63");
	CHECK(W(info)[0] == 2 && W(info)[1] == 2, "2^63: parameter 2, reason 2 (%u %u)", W(info)[0], W(info)[1]);
	vals[1] = fake_large(nine, 9, 1);
	a[1] = fake_array(fakeArray, vals, 3);
	EXPECT_INT(pBind, 4, a, SL_BAD_VALUE, "-(2^64 + 1)");
	vals[1] = fake_boxed_float(NAN);
	a[1] = fake_array(fakeArray, vals, 3);
	EXPECT_INT(pBind, 4, a, SL_BAD_VALUE, "NaN");
	CHECK(W(info)[0] == 2 && W(info)[1] == 3, "NaN: reason 3");
	vals[1] = fake_boxed_float(-HUGE_VAL);
	a[1] = fake_array(fakeArray, vals, 3);
	EXPECT_INT(pBind, 4, a, 0, "-Inf binds");
	vals[2] = wstrU(surrogate, 1);
	a[1] = fake_array(fakeArray, vals, 3);
	EXPECT_INT(pBind, 4, a, SL_BAD_VALUE, "a surrogate");
	CHECK(W(info)[0] == 3 && W(info)[1] == 4, "a surrogate: parameter 3, reason 4");
	/* kind 1: a ByteArray as UTF-8 TEXT */
	vals[2] = barray("\xc3\xa9", 2);
	a[1] = fake_array(fakeArray, vals, 3);
	kinds = barray("\0\0\x01", 3);
	a[2] = kinds;
	EXPECT_INT(pBind, 4, a, 0, "kind 1 valid UTF-8");
	vals[2] = barray("\xc3", 1);
	a[1] = fake_array(fakeArray, vals, 3);
	EXPECT_INT(pBind, 4, a, SL_BAD_UTF8, "kind 1 invalid UTF-8");
	CHECK(W(info)[0] == 3 && W(info)[1] == 5, "invalid UTF-8: reason 5");
	vals[2] = bstr("x");
	a[1] = fake_array(fakeArray, vals, 3);
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "kind 1 of a ByteString");
	a[2] = barray("\0\0\x02", 3);
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "kind 2");
	a[2] = barray("\0\0", 2);
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "kinds of 2 for 3 parameters");
	a[2] = words(3);
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "kinds a WordArray");
	a[2] = fakeNil;
	/* refused elements (CS-m4: never -4 for a format the glue does not know) */
	{
		sqInt refused[6];
		const char *what[6] = { "a Fraction", "a Character", "an Array", "a forwarder", "a CompiledMethod",
		                        "a Float64Array" };
		int k;

		refused[0] = fake_new(fakeFraction, 0);
		refused[1] = fake_character('a');
		refused[2] = array(1);
		refused[3] = fake_forwarder();
		refused[4] = fake_compiled_method(4);
		refused[5] = fake_new(fakeFloat64Array, 1);
		for (k = 0; k < 6; k++) {
			vals[1] = refused[k];
			a[1] = fake_array(fakeArray, vals, 3);
			EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, what[k]);
		}
	}
	/* TEXT only from ByteString, ByteSymbol, WideString and WideSymbol (glue-3) */
	{
		sqInt refused[6], accepted[4];
		const char *what[6] = { "a WordArray as TEXT", "a Bitmap as TEXT", "an IntegerArray as TEXT",
		                        "a bytes subclass of ByteString as TEXT", "a DoubleByteArray as TEXT",
		                        "a LargePositiveInteger above int64 is no TEXT" };
		const char *ok[4] = { "a ByteString", "a ByteSymbol", "a WideString", "a WideSymbol" };
		int k;

		refused[0] = fake_words(fakeWordArray, (const uint32_t *)"A\0\0\0B\0\0\0", 2);
		refused[1] = fake_words(fakeBitmap, (const uint32_t *)"A\0\0\0B\0\0\0", 2);
		refused[2] = fake_words(fakeIntegerArray, (const uint32_t *)"A\0\0\0B\0\0\0", 2);
		refused[3] = fake_bytes(fakeMyString, "ab", 2);
		refused[4] = fake_new(fakeDoubleByteArray, 2);
		refused[5] = fake_large(nine, 9, 0);
		for (k = 0; k < 5; k++) {
			vals[1] = refused[k];
			a[1] = fake_array(fakeArray, vals, 3);
			EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, what[k]);
		}
		vals[1] = refused[5];
		a[1] = fake_array(fakeArray, vals, 3);
		EXPECT_INT(pBind, 4, a, SL_BAD_VALUE, what[5]);
		accepted[0] = bstr("ab");
		accepted[1] = fake_bytes(fakeByteSymbol, "ab", 2);
		accepted[2] = wstr("ab");
		accepted[3] = fake_words(fakeWideSymbol, (const uint32_t *)"a\0\0\0b\0\0\0", 2);
		vals[2] = fakeNil;
		for (k = 0; k < 4; k++) {
			int64_t check = prepare(db, "SELECT typeof(?1) || ?1");
			sqInt one[1], rows = fakeNil;
			size_t n = 0;

			vals[1] = accepted[k];
			a[1] = fake_array(fakeArray, vals, 3);
			EXPECT_INT(pBind, 4, a, 0, ok[k]);
			one[0] = accepted[k];
			CHECK(bindWith(check, fake_array(fakeArray, one, 1), fakeNil, words(2)) == 0, "%s binds", ok[k]);
			stepAll(check, 16, 0, &rows, &n);
			CHECK(n == 1 && isString(fake_slot(rows, 0), "textab"), "%s binds as TEXT", ok[k]);
			release(check);
		}
	}
	vals[1] = I(2);
	vals[2] = I(3);
	a[1] = fake_array(fakeArray, vals, 2);
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "2 values for 3 parameters");
	a[1] = fake_array(fakeArraySubclass, vals, 3);
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "an Array subclass (OrderedCollection's kind)");
	a[1] = fake_array(fakeArray, vals, 3);
	a[3] = words(1);
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "info of 1 word");
	a[3] = words(2);
	fake_set_immutable(a[3], 1);
	EXPECT_FAIL(pBind, 4, a, PrimErrNoModification, "info immutable");
	{
		int k;

		for (k = 0; k < WRONG_WORDS; k++) {
			a[3] = wrongWords(k, 2);
			EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, wrongWordsNames[k]);
		}
	}
	a[3] = info;
	a[0] = I(db);
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "a connection as the statement");
	a[0] = I(stmt);
	EXPECT_INT(pBind, 4, a, 0, "bind after the refusals");
	release(stmt);
	a[0] = I(stmt);
	EXPECT_FAIL(pBind, 4, a, PrimErrNotFound, "bind of a released statement");
	release(db);
}

/* 3 rows x 6 columns under an allocator refusing the n-th object: every
   row once, in order (the pending row) */
static void
checkPending(void)
{
	int64_t db = memory(), stmt;
	int n, code, total = 0;
	sqInt codes[2] = { PrimErrNoMemory, PrimErrBadReceiver };

	section = "G5 pending";
	RUN(db, "CREATE TABLE p(a, b, c, d, e, f)");
	RUN(db, "INSERT INTO p VALUES (1, 'one', x'01', 1.5, 9223372036854775807, '\xe4\xb8\xad'),"
	        "(2, 'two', x'02', 2.5e300, -9223372036854775808, 'b'), (3, 'three', x'03', 3.5, 3, '\xc3\xa9')");
	{
		FakeAnswer f;

		stmt = prepare(db, "SELECT * FROM p ORDER BY a");
		f = stepInto(stmt, array(24), 4, limitsNew(0, 10000, 0, 0), words(10), wideProto());
		total = f.allocations;
		CHECK(f.returned && fake_int_value(f.value) == 101 && total >= 12, "3 rows in %d allocations", total);
		release(stmt);
	}
	for (code = 0; code < 2; code++) {
		for (n = 0; n < total + 2; n++) {
			sqInt header = words(10);
			int seen = 0, calls = 0, needGc = 0, noMemory = 0;
			int64_t status = 0;

			stmt = prepare(db, "SELECT * FROM p ORDER BY a");
			while (calls++ < 100) {
				sqInt values = array(4 * 6);
				FakeAnswer f;

				fake_set_budget(calls == 1 ? n : -1, codes[code]);
				f = stepInto(stmt, values, 4, limitsNew(0, 10000, 0, 0), header, wideProto());
				fake_set_budget(-1, PrimErrNoMemory);
				if (!f.returned) {
					CHECK(f.code == codes[code], "n %d: failure %lld, not %lld", n, (long long)f.code,
					      (long long)codes[code]);
					noMemory++;
					continue;
				}
				status = fake_int_value(f.value);
				{
					uint32_t k;

					for (k = 0; k < W(header)[0]; k++) {
						sqInt first = fake_slot(values, k * 6);

						CHECK(fake_is_int(first) && fake_int_value(first) == seen + 1, "n %d: row %u is %lld, not %d",
						      n, k, (long long)fake_int_value(first), seen + 1);
						seen++;
					}
					for (k = W(header)[0] * 6; k < 24; k++) {
						CHECK(fake_slot(values, k) == fakeNil, "n %d: slot %u after the rows was written", n, k);
					}
				}
				if (status == SL_NEED_GC) {
					needGc++;
					CHECK(W(header)[0] >= 1 && (W(header)[1] & (SL_FETCH_PENDING | SL_FETCH_ALLOCATION)) ==
					      (SL_FETCH_PENDING | SL_FETCH_ALLOCATION), "NEED_GC with k >= 1, pending");
					continue;
				}
				if (status != 100) {
					break;
				}
			}
			CHECK(status == 101 && seen == 3, "n %d code %d: status %lld, %d rows", n, code, (long long)status, seen);
			CHECK(n >= total || needGc + noMemory >= 1, "n %d: the refusal was not seen", n);
			release(stmt);
		}
	}
	release(db);
}

static void
checkStep(void)
{
	int64_t db = memory(), stmt, stale;
	sqInt a[6], values, header = words(10), limits;
	FakeAnswer f;

	section = "G5 step";
	stmt = prepare(db, "SELECT 1, 'a'");
	values = array(512);
	f = stepInto(stmt, values, 256, limitsNew(0xFFFFFFFFu, 0, 0, 0), header, wideProto());
	CHECK(f.returned && fake_int_value(f.value) == 101, "SELECT 1, 'a' answers 101");
	CHECK(W(header)[0] == 1 && fake_int_value(fake_slot(values, 0)) == 1 && isString(fake_slot(values, 1), "a")
	      && fake_slot(values, 2) == fakeNil, "its row");
	CHECK((W(header)[1] & SL_FETCH_RESET) && W(header)[4] == 1 && W(header)[5] == 1 && W(header)[8] != 0
	      && W(header)[9] == 0, "header flags %x", W(header)[1]);
	a[0] = I(stmt);
	a[1] = array(2);
	a[2] = I(1);
	a[3] = limitsNew(0, 0, 0, 0);
	a[4] = words(10);
	a[5] = wideProto();
	/* the contract */
	a[2] = I(0);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "max 0");
	a[2] = I(4097);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "max 4097");
	a[2] = I(2);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "values of 2 for 2 rows of 2");
	a[2] = I(1);
	W(a[3])[5] = 1;
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "limits [5] not 0 (R9)");
	W(a[3])[5] = 0;
	W(a[3])[3] = 3;
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "text mode 3");
	W(a[3])[3] = 0;
	a[3] = words(7);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "limits of 7 words");
	a[3] = limitsNew(0, 0, 0, 0);
	a[4] = words(9);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "header of 9 words");
	a[4] = a[3];
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "header == limits (R8)");
	a[4] = words(10);
	fake_set_immutable(a[4], 1);
	EXPECT_FAIL(pStep, 6, a, PrimErrNoModification, "header immutable");
	{
		int k;

		for (k = 0; k < WRONG_WORDS; k++) {
			a[4] = wrongWords(k, 10);
			EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, wrongWordsNames[k]);
		}
		a[4] = words(10);
		for (k = 0; k < WRONG_WORDS; k++) {
			a[3] = wrongWords(k, 8);
			if (k != 5) {
				memset(fake_body(a[3]), 0, 8 * 4);
			}
			EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, wrongWordsNames[k]);
		}
		a[3] = limitsNew(0, 0, 0, 0);
	}
	a[4] = words(10);
	fake_set_immutable(a[1], 1);
	EXPECT_FAIL(pStep, 6, a, PrimErrNoModification, "values immutable");
	a[1] = fake_new(fakeArraySubclass, 2);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "values not an Array");
	a[1] = fake_new(fakeWeakArray, 2);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "values a WeakArray");
	a[1] = array(2);
	/* wideProto (CS-M4) */
	a[5] = fake_boxed_float(1.0);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "wideProto a BoxedFloat64");
	a[5] = fake_words(fakeWideSymbol, (const uint32_t *)"a\0\0\0", 1);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "wideProto a WideSymbol");
	a[5] = wstr("x");
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "wideProto a non-empty WideString");
	a[5] = fake_new(fakeByteString, 0);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "wideProto a ByteString");
	a[5] = words(0);
	f = callStore(pStep, 6, a, a[1]);
	CHECK(f.returned && fake_int_value(f.value) == 100 && fake_int_value(fake_slot(a[1], 0)) == 1,
	      "wideProto an empty WordArray passes (max 1: ROW)");
	a[5] = wideProto();
	a[0] = I(db);
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "a connection as the statement");
	release(stmt);

	/* text modes */
	stmt = prepare(db, "SELECT 'ok', CAST(x'61FF' AS TEXT)");
	values = array(2);
	f = stepInto(stmt, values, 1, limitsNew(0, 0, 1, 0), header, wideProto());
	CHECK(f.returned && fake_int_value(f.value) == SL_BAD_UTF8 && W(header)[6] == 2 && W(header)[0] == 0,
	      "strict mode: -5, column 2");
	values = array(2);
	f = stepInto(stmt, values, 1, limitsNew(0, 0, 0, 0), header, wideProto());
	CHECK(f.returned && fake_int_value(f.value) == 100 && (W(header)[1] & SL_FETCH_REPLACED), "replace mode: bit6");
	release(stmt);

	/* columns changed (CS-M2): -8, the row pending, an undersized values refused */
	RUN(db, "CREATE TABLE c(x)");
	RUN(db, "INSERT INTO c VALUES (1), (2)");
	stmt = prepare(db, "SELECT * FROM c");
	RUN(db, "ALTER TABLE c ADD COLUMN y DEFAULT 7");
	values = array(4);
	f = stepInto(stmt, values, 4, limitsNew(0, 0, 0, 0), header, wideProto());
	CHECK(f.returned && fake_int_value(f.value) == SL_COLUMNS_CHANGED && W(header)[0] == 0, "-8 at the first row");
	a[0] = I(stmt);
	a[1] = values;
	a[2] = I(4);
	a[3] = limitsNew(0, 0, 0, 0);
	a[4] = header;
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "values for the old columns after -8");
	values = array(8);
	f = stepInto(stmt, values, 4, limitsNew(0, 0, 0, 0), header, wideProto());
	CHECK(f.returned && fake_int_value(f.value) == 101 && W(header)[0] == 2 && fake_int_value(fake_slot(values, 1)) == 7
	      && fake_int_value(fake_slot(values, 2)) == 2, "the rows with the new column");
	release(stmt);

	/* more than 64 columns, and SQLite's heap refuses the C buffer of one
	   row's objects: 7 with the statement reset and the header filled
	   (autocommit, execution), as the engine answers for its own buffers;
	   the next call starts again from the first row */
	{
		char sql[1200], *p = sql;
		int k;
		uint32_t execution;

		p += sprintf(p, "CREATE TABLE w(c0");
		for (k = 1; k < 65; k++) {
			p += sprintf(p, ", c%d", k);
		}
		sprintf(p, ")");
		RUN(db, sql);
		RUN(db, "INSERT INTO w(c0) VALUES (1), (2), (3)");
		stmt = prepare(db, "SELECT * FROM w ORDER BY c0");
		values = array(65);
		f = stepInto(stmt, values, 1, limitsNew(0, 0, 0, 0), header, wideProto());
		execution = W(header)[8];
		CHECK(f.returned && fake_int_value(f.value) == 100 && fake_int_value(fake_slot(values, 0)) == 1,
		      "65 columns: the first row");
		sl_test_force_alloc_failure(1, 0);
		values = array(65);
		f = stepInto(stmt, values, 1, limitsNew(0, 0, 0, 0), header, wideProto());
		sl_test_force_alloc_failure(0, 0);
		CHECK(f.returned && fake_int_value(f.value) == SL_SQLITE_NOMEM && W(header)[0] == 0
		      && (W(header)[1] & SL_FETCH_RESET) && W(header)[4] == 1 && W(header)[5] == 1
		      && W(header)[8] == execution + 1 && fake_slot(values, 0) == fakeNil,
		      "65 columns without a C buffer: %lld, flags %x, autocommit %u/%u, execution %u",
		      (long long)fake_int_value(f.value), W(header)[1], W(header)[4], W(header)[5], W(header)[8]);
		f = stepInto(stmt, values, 1, limitsNew(0, 0, 0, 0), header, wideProto());
		CHECK(f.returned && fake_int_value(f.value) == 100 && fake_int_value(fake_slot(values, 0)) == 1,
		      "65 columns: the first row again after the reset");
		release(stmt);
	}

	/* stale cursor and reset */
	stmt = prepare(db, "SELECT x FROM c");
	values = array(1);
	f = stepInto(stmt, values, 1, limitsNew(0, 0, 0, 0), header, wideProto());
	stale = W(header)[8];
	CHECK(f.returned && fake_int_value(f.value) == 100, "first row");
	a[0] = I(stmt);
	a[1] = fakeTrueObject;
	EXPECT_INT(pReset, 2, a, 0, "reset clear: true");
	a[1] = I(1);
	EXPECT_FAIL(pReset, 2, a, PrimErrBadArgument, "reset clear: 1");
	limits = limitsNew(0, 0, 0, (uint32_t)stale);
	f = stepInto(stmt, array(1), 1, limits, header, wideProto());
	CHECK(f.returned && fake_int_value(f.value) == SL_STALE_CURSOR, "-10 after a reset (CS-m5)");
	release(stmt);
	release(db);
}


/*** G6 backups, blobs, images ***/

static void
checkBackupBlob(void)
{
	int64_t src = memory(), dst = memory(), backup, blob;
	sqInt a[6], header = words(4), r, bytes;
	char data[100];

	section = "G6 backup";
	RUN(src, "CREATE TABLE t(x)");
	RUN(src, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 60) "
	         "INSERT INTO t SELECT randomblob(900) FROM c");
	a[0] = I(dst);
	a[1] = bstr("main");
	a[2] = I(src);
	a[3] = bstr("main");
	backup = intAnswer(pBackupInit, 4, a);
	CHECK(isHandle(backup), "backup init");
	a[2] = I(dst);
	EXPECT_FAIL(pBackupInit, 4, a, PrimErrBadArgument, "dst == src");
	a[2] = I(src);
	a[1] = fake_bytes(fakeByteString, "ma\0in", 5);
	EXPECT_FAIL(pBackupInit, 4, a, PrimErrBadArgument, "a name with a NUL");
	a[1] = bstr("main");
	a[0] = I(backup);
	a[1] = I(1);
	a[2] = header;
	EXPECT_INT(pBackupStep, 3, a, 0, "one page: more to copy");
	CHECK(W(header)[1] > 10 && W(header)[0] == W(header)[1] - 1, "remaining %u of %u", W(header)[0], W(header)[1]);
	/* the destination is refused while the backup lives (CS-M1) */
	{
		int64_t stmt = prepare(dst, "SELECT 1");

		CHECK(stmt == SL_BACKUP_DESTINATION, "prepare on the destination answers %lld", (long long)stmt);
	}
	a[1] = I(0);
	EXPECT_FAIL(pBackupStep, 3, a, PrimErrBadArgument, "0 pages");
	a[1] = I(1025);
	EXPECT_FAIL(pBackupStep, 3, a, PrimErrBadArgument, "1025 pages");
	a[1] = I(1024);
	a[2] = words(3);
	EXPECT_FAIL(pBackupStep, 3, a, PrimErrBadArgument, "header of 3 words");
	a[2] = words(4);
	fake_set_immutable(a[2], 1);
	EXPECT_FAIL(pBackupStep, 3, a, PrimErrNoModification, "header immutable");
	{
		int k;

		for (k = 0; k < WRONG_WORDS; k++) {
			a[2] = wrongWords(k, 4);
			EXPECT_FAIL(pBackupStep, 3, a, PrimErrBadArgument, wrongWordsNames[k]);
		}
	}
	a[2] = header;
	EXPECT_INT(pBackupStep, 3, a, 101, "1024 pages: DONE");
	CHECK(W(header)[0] == 0, "nothing remains");
	{
		/* finished at DONE: replacing the destination before the release is
		   safe (ASan: sqlite3_backup_finish used to roll back the freed
		   B-tree), and a later step answers DONE again */

		sqInt b2[4];
		sqInt image;

		b2[0] = I(dst);
		b2[1] = bstr("main");
		image = answerOf(pSerialize, 2, b2);
		b2[2] = image;
		b2[3] = fakeFalseObject;
		EXPECT_INT(pDeserialize, 4, b2, 0, "deserialize into the destination after DONE");
		EXPECT_INT(pBackupStep, 3, a, 101, "a step after DONE");
	}
	CHECK(release(backup), "release of the backup");
	CHECK(fake_int_value(value1(dst, "SELECT count(*) FROM t", 0)) == 60, "the copy has 60 rows");

	section = "G6 blob";
	RUN(dst, "CREATE TABLE b(x BLOB)");
	RUN(dst, "INSERT INTO b VALUES (zeroblob(100))");
	a[0] = I(dst);
	a[1] = bstr("main");
	a[2] = bstr("b");
	a[3] = bstr("x");
	a[4] = I(1);
	a[5] = fakeTrueObject;
	blob = intAnswer(pBlobOpen, 6, a);
	CHECK(isHandle(blob), "blob open");
	a[4] = fake_large((const uint8_t *)"\0\0\0\0\0\0\0\x80\x01", 9, 0);
	EXPECT_FAIL(pBlobOpen, 6, a, PrimErrBadArgument, "rowid beyond int64");
	a[4] = I(1);
	a[5] = I(1);
	EXPECT_FAIL(pBlobOpen, 6, a, PrimErrBadArgument, "writable: 1");
	a[5] = fakeTrueObject;
	a[3] = bstr("nocol");
	EXPECT_INT(pBlobOpen, 6, a, 1, "no such column");
	memset(data, 'z', sizeof data);
	bytes = barray(data, 10);
	a[0] = I(blob);
	a[1] = I(90);
	a[2] = bytes;
	a[3] = I(0);
	a[4] = I(10);
	EXPECT_INT(pBlobWrite, 5, a, 0, "write 10 at 90");
	a[1] = I(95);
	EXPECT_INT(pBlobWrite, 5, a, 1, "write past the end: 1");
	a[1] = I(0);
	a[3] = I(5);
	a[4] = I(6);
	EXPECT_FAIL(pBlobWrite, 5, a, PrimErrBadIndex, "index + count past the ByteArray");
	a[3] = I(-1);
	a[4] = I(1);
	EXPECT_FAIL(pBlobWrite, 5, a, PrimErrBadIndex, "index -1");
	a[3] = I(0);
	a[1] = I(((sqInt)1 << 31));
	EXPECT_FAIL(pBlobWrite, 5, a, PrimErrBadIndex, "offset 2^31");
	a[1] = I(0);
	a[2] = words(3);
	EXPECT_FAIL(pBlobWrite, 5, a, PrimErrBadArgument, "a WordArray source");
	a[2] = fake_bytes(fakeByteString, "abc", 3);
	EXPECT_FAIL(pBlobWrite, 5, a, PrimErrBadArgument, "a ByteString source");
	bytes = fake_new(fakeByteArray, 20);
	a[1] = I(85);
	a[2] = bytes;
	a[3] = I(5);
	a[4] = I(15);
	EXPECT_INT(pBlobRead, 5, a, 0, "read 15 at 85 into 5");
	CHECK(memcmp((char *)fake_body(bytes) + 5, "\0\0\0\0\0zzzzzzzzzz", 15) == 0, "the bytes read");
	fake_set_immutable(bytes, 1);
	EXPECT_FAIL(pBlobRead, 5, a, PrimErrNoModification, "read into an immutable ByteArray");
	a[0] = I(blob);
	a[1] = fakeNil;
	r = answerOf(pBlobInfo, 2, a);
	CHECK(fake_size(r) == 2 && fake_int_value(fake_slot(r, 0)) == 0 && fake_int_value(fake_slot(r, 1)) == 100,
	      "blob info");
	a[1] = I(2);
	/* the answer is allocated before the reopen: a failed allocation
	   reopens nothing, and the retry (R12) answers the reopen's own code */
	fake_set_budget(0, PrimErrNoMemory);
	{
		FakeAnswer f = call(pBlobInfo, 2, a);

		fake_set_budget(-1, PrimErrNoMemory);
		CHECK(!f.returned && f.code == PrimErrNoMemory, "blob info without memory fails with %lld",
		      (long long)f.code);
	}
	r = answerOf(pBlobInfo, 2, a);
	CHECK(fake_int_value(fake_slot(r, 0)) == 1, "reopen of a missing row: 1");
	a[1] = bstr("1");
	EXPECT_FAIL(pBlobInfo, 2, a, PrimErrBadArgument, "reopen of a String");
	CHECK(release(blob), "release of the blob");

	section = "G6 images";
	a[0] = I(dst);
	a[1] = bstr("main");
	r = answerOf(pSerialize, 2, a);
	CHECK(fake_class_of(r) == fakeByteArray && fake_size(r) > 50000, "serialize: %zu bytes", fake_size(r));
	everyAllocationFails(pSerialize, 2, a, "serialize");
	a[1] = bstr("nosuch");
	EXPECT_INT(pSerialize, 2, a, 1, "serialize of a missing schema");
	a[0] = I(src);
	a[1] = bstr("main");
	a[2] = r;
	a[3] = fakeFalseObject;
	EXPECT_INT(pDeserialize, 4, a, 0, "deserialize");
	CHECK(fake_int_value(value1(src, "SELECT count(*) FROM b", 0)) == 1, "the deserialized database");
	a[2] = fake_bytes(fakeByteString, "abc", 3);
	EXPECT_FAIL(pDeserialize, 4, a, PrimErrBadArgument, "deserialize of a ByteString");
	a[2] = r;
	a[3] = I(0);
	EXPECT_FAIL(pDeserialize, 4, a, PrimErrBadArgument, "readOnly: 0");
	release(src);
	release(dst);
}


/*** G7 sessions ***/

static void
checkSessions(void)
{
	int64_t db = memory(), other = memory(), session;
	sqInt a[8], r, cs, ps, changes, log, header = words(6), policy;
	size_t k;

	section = "G7 session";
	RUN(db, "CREATE TABLE s(k INTEGER PRIMARY KEY, v)");
	RUN(other, "CREATE TABLE s(k INTEGER PRIMARY KEY, v)");
	RUN(other, "INSERT INTO s VALUES (2, 'theirs')");
	a[0] = I(db);
	a[1] = bstr("main");
	session = intAnswer(pSessionCreate, 2, a);
	CHECK(isHandle(session), "session create");
	a[0] = I(session);
	a[1] = fakeNil;
	EXPECT_INT(pSessionAttach, 2, a, 0, "attach every table");
	a[1] = I(1);
	EXPECT_FAIL(pSessionAttach, 2, a, PrimErrBadArgument, "attach 1");
	RUN(db, "INSERT INTO s VALUES (1, 'a'), (2, '\xe4\xb8\xad'), (3, 3.5)");
	RUN(db, "UPDATE s SET v = 'b' WHERE k = 1");
	a[1] = I(-1);
	a[2] = I(-1);
	r = answerOf(pSessionConfig, 3, a);
	CHECK(fake_size(r) == 5 && fake_slot(r, 0) == fakeTrueObject && fake_slot(r, 1) == fakeFalseObject
	      && fake_slot(r, 2) == fakeFalseObject && fake_int_value(fake_slot(r, 4)) > 0, "session config");
	a[1] = I(2);
	EXPECT_FAIL(pSessionConfig, 3, a, PrimErrBadArgument, "enable 2");
	a[1] = fakeFalseObject;
	cs = answerOf(pSessionChangeset, 2, a);
	CHECK(fake_class_of(cs) == fakeByteArray && fake_size(cs) > 20, "changeset");
	a[1] = fakeTrueObject;
	ps = answerOf(pSessionChangeset, 2, a);
	CHECK(fake_class_of(ps) == fakeByteArray, "patchset");
	a[1] = fakeNil;
	EXPECT_FAIL(pSessionChangeset, 2, a, PrimErrBadArgument, "patchset: nil");

	section = "G7 decode";
	a[0] = cs;
	a[1] = wideProto();
	changes = answerOf(pChangesetDecode, 2, a);
	CHECK(fake_class_of(changes) == fakeArray && fake_size(changes) == 3, "3 changes");
	for (k = 0; k < fake_size(changes); k++) {
		sqInt c = fake_slot(changes, k);

		CHECK(fake_size(c) == 6 && isString(fake_slot(c, 0), "s") && isString(fake_slot(c, 1), "insert")
		      && fake_slot(c, 2) == fakeFalseObject && fake_slot(c, 3) == fakeNil
		      && fake_size(fake_slot(c, 4)) == 2 && isBytesOf(fake_slot(c, 5), fakeByteArray, "\x02\x02", 2),
		      "change %zu", k);
	}
	{
		uint32_t cjk[1] = { 0x4E2D };
		int found = 0;

		for (k = 0; k < fake_size(changes); k++) {
			sqInt after = fake_slot(fake_slot(changes, k), 4);

			found += fake_int_value(fake_slot(after, 0)) == 2 && isWide(fake_slot(after, 1), cjk, 1);
		}
		CHECK(found == 1, "a decoded value above Latin-1");
	}
	everyAllocationFails(pChangesetDecode, 2, a, "decode");
	a[0] = barray("\x54\x02\x01s\0\x12\x01\x01\0\0\0\0\0\0\0\x01", 15);
	r = answerOf(pChangesetDecode, 2, a);
	CHECK(fake_is_int(r) || fake_class_of(r) == fakeArray, "a cut changeset answers a code or changes");
	a[0] = cs;
	a[1] = fake_boxed_float(2.0);
	EXPECT_FAIL(pChangesetDecode, 2, a, PrimErrBadArgument, "decode with a BoxedFloat64 wideProto");
	a[0] = words(4);
	a[1] = wideProto();
	EXPECT_FAIL(pChangesetDecode, 2, a, PrimErrBadArgument, "decode of a WordArray");

	section = "G7 invert, combine";
	a[0] = cs;
	r = answerOf(pChangesetInvert, 1, a);
	CHECK(fake_class_of(r) == fakeByteArray && fake_size(r) > 20, "invert");
	a[0] = ps;
	EXPECT_INT(pChangesetInvert, 1, a, 11, "invert of a patchset");
	a[0] = array2(cs, r);
	a[1] = fakeFalseObject;
	r = answerOf(pChangesetCombine, 2, a);
	CHECK(fake_class_of(r) == fakeByteArray, "combine of a changeset and its inverse");
	a[0] = array(0);
	r = answerOf(pChangesetCombine, 2, a);
	CHECK(fake_class_of(r) == fakeByteArray && fake_size(r) == 0, "combine of nothing");
	a[0] = array2(cs, fake_forwarder());
	EXPECT_FAIL(pChangesetCombine, 2, a, PrimErrBadArgument, "combine with a forwarder (CS-m4)");
	a[0] = array2(cs, words(2));
	EXPECT_FAIL(pChangesetCombine, 2, a, PrimErrBadArgument, "combine with a WordArray");
	a[0] = fake_array(fakeArraySubclass, &cs, 1);
	EXPECT_FAIL(pChangesetCombine, 2, a, PrimErrBadArgument, "combine of an Array subclass");
	a[0] = array2(cs, ps);
	a[1] = fakeFalseObject;
	r = answerOf(pChangesetCombine, 2, a);
	CHECK(fake_is_int(r) && fake_int_value(r) != 0, "combine of a changeset and a patchset answers a code");

	section = "G7 apply";
	policy = barray("\0\0\0\x02\0\0", 6);     /* ABORT on CONFLICT */
	log = array(4);
	a[0] = I(other);
	a[1] = cs;
	a[2] = fakeNil;
	a[3] = policy;
	a[4] = I(0);
	a[5] = limitsNew(0, 10000, 0, 0);
	a[6] = log;
	a[7] = header;
	{
		FakeAnswer f = callStore(pChangesetApply, 8, a, log);

		CHECK(f.returned && fake_int_value(f.value) == 4, "apply aborts on the conflict: %lld",
		      (long long)fake_int_value(f.value));
	}
	CHECK(W(header)[0] == 1 && W(header)[1] == 1 && W(header)[4] == 1 && W(header)[5] == 1, "header %u %u",
	      W(header)[0], W(header)[1]);
	r = fake_slot(log, 0);
	CHECK(fake_size(r) == 3 && fake_int_value(fake_slot(r, 0)) == SL_CONFLICT_CONFLICT
	      && isString(fake_slot(r, 1), "insert") && isString(fake_slot(r, 2), "s"), "the log entry");
	CHECK(fake_int_value(value1(other, "SELECT count(*) FROM s", 0)) == 1, "nothing applied");
	a[3] = barray("\0\0\0\x01\0\0", 6);     /* REPLACE on CONFLICT */
	a[6] = array(0);
	{
		FakeAnswer f = callStore(pChangesetApply, 8, a, a[6]);

		CHECK(f.returned && fake_int_value(f.value) == 0 && (W(header)[3] & SL_APPLIED_LOG_FULL), "apply with REPLACE");
	}
	CHECK(fake_int_value(value1(other, "SELECT count(*) FROM s", 0)) == 3, "3 rows applied");
	a[3] = barray("\0\0\x01\0\0\0", 6);
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "REPLACE for NOTFOUND");
	a[3] = barray("\0\0\0\x03\0\0", 6);
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "policy 3");
	a[3] = barray("\0\0\0\0\0", 5);
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "policy of 5 bytes");
	a[3] = policy;
	a[4] = I(16);
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "flag 16");
	a[4] = I(0);
	a[2] = array2(bstr("s"), fake_forwarder());
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "a forwarder among the names (CS-m4)");
	a[2] = array2(bstr("s"), fake_bytes(fakeByteString, "a\0", 2));
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "a name with a NUL");
	a[2] = fakeNil;
	a[6] = header;
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "log == header");
	a[6] = array(1);
	a[7] = a[5];
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "header == limits (R8)");
	a[7] = words(5);
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "header of 5 words");
	{
		int k;
		sqInt limits = a[5];

		for (k = 0; k < WRONG_WORDS; k++) {
			a[7] = wrongWords(k, 6);
			EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, wrongWordsNames[k]);
		}
		a[7] = header;
		for (k = 0; k < WRONG_WORDS; k++) {
			a[5] = wrongWords(k, 8);
			if (k != 5) {
				memset(fake_body(a[5]), 0, 8 * 4);
			}
			EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, wrongWordsNames[k]);
		}
		a[5] = limits;
	}
	a[7] = header;
	fake_set_immutable(a[6], 1);
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrNoModification, "log immutable");
	a[6] = fake_new(fakeArraySubclass, 1);
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "log not an Array");
	a[6] = array(1);
	W(a[5])[4] = 1;
	EXPECT_FAIL(pChangesetApply, 8, a, PrimErrBadArgument, "limits [4] not 0");
	W(a[5])[4] = 0;
	/* only table t: nothing of s applies */
	RUN(other, "DELETE FROM s");
	a[2] = array2(bstr("t"), wstr("u"));
	{
		FakeAnswer f = callStore(pChangesetApply, 8, a, a[6]);

		CHECK(f.returned && fake_int_value(f.value) == 0, "apply filtered");
	}
	CHECK(fake_int_value(value1(other, "SELECT count(*) FROM s", 0)) == 0, "the filter kept s out");
	/* an empty Array selects no table (nil is every table) */
	a[2] = array(0);
	{
		FakeAnswer f = callStore(pChangesetApply, 8, a, a[6]);

		CHECK(f.returned && fake_int_value(f.value) == 0, "apply with #()");
	}
	CHECK(fake_int_value(value1(other, "SELECT count(*) FROM s", 0)) == 0, "#() applies nothing");
	/* the log's allocations refused: the apply goes on, the code is cleared (R11) */
	a[2] = fakeNil;
	RUN(other, "INSERT INTO s VALUES (1, 'x'), (2, 'y'), (3, 'z')");
	a[3] = barray("\0\0\0\0\0\0", 6);
	a[6] = array(3);
	fake_set_budget(1, PrimErrNoMemory);
	{
		FakeAnswer f = callStore(pChangesetApply, 8, a, a[6]);

		fake_set_budget(-1, PrimErrNoMemory);
		CHECK(f.returned && fake_int_value(f.value) == 0 && (W(header)[3] & SL_APPLIED_LOG_NOMEM) && W(header)[0] == 3,
		      "a refused log entry stops the log only");
	}
	CHECK(release(session), "release of the session");
	release(db);
	release(other);
}


/*** G8 text ***/

static void
checkText(void)
{
	sqInt a[3], r;
	uint32_t wide[3] = { 'a', 0x4E2D, 0x10FFFF }, bad[2] = { 'a', 0x110000 };

	section = "G8 encode";
	a[0] = bstr("a\xe9");
	r = answerOf(pUtf8Encode, 1, a);
	CHECK(isBytesOf(r, fakeByteArray, "a\xc3\xa9", 3), "Latin-1 to UTF-8");
	a[0] = wstrU(wide, 3);
	r = answerOf(pUtf8Encode, 1, a);
	CHECK(isBytesOf(r, fakeByteArray, "a\xe4\xb8\xad\xf4\x8f\xbf\xbf", 8), "WideString to UTF-8");
	a[0] = wstrU(bad, 2);
	EXPECT_INT(pUtf8Encode, 1, a, SL_BAD_VALUE, "16r110000");
	a[0] = barray("a", 1);
	EXPECT_FAIL(pUtf8Encode, 1, a, PrimErrBadArgument, "encode of a ByteArray");
	a[0] = I(3);
	EXPECT_FAIL(pUtf8Encode, 1, a, PrimErrBadArgument, "encode of 3");
	a[0] = bstr("");
	r = answerOf(pUtf8Encode, 1, a);
	CHECK(isBytesOf(r, fakeByteArray, "", 0), "encode of ''");
	everyAllocationFails(pUtf8Encode, 1, a, "encode");

	section = "G8 count";
	a[0] = barray("a\xc3\xa9\xe2\x82\xac" "b", 7);
	a[1] = I(0);
	a[2] = I(7);
	EXPECT_INT(pUtf8Count, 3, a, 4, "count 0..7");
	a[1] = I(2);
	EXPECT_INT(pUtf8Count, 3, a, 3, "count 2..7 (a stray continuation byte)");
	a[1] = I(3);
	a[2] = I(2);
	EXPECT_FAIL(pUtf8Count, 3, a, PrimErrBadIndex, "count 3..2");
	a[1] = I(0);
	a[2] = I(8);
	EXPECT_FAIL(pUtf8Count, 3, a, PrimErrBadIndex, "count 0..8");
	a[2] = bstr("1");
	EXPECT_FAIL(pUtf8Count, 3, a, PrimErrBadArgument, "count to a String");
	a[0] = bstr("abc");
	a[2] = I(1);
	EXPECT_FAIL(pUtf8Count, 3, a, PrimErrBadArgument, "count of a ByteString");
}


/*** G9 aliasing (R8) ***/

static void
checkAliasing(void)
{
	int64_t db = memory(), stmt = prepare(db, "SELECT 1"), stmt2 = prepare(db, "SELECT ?");
	sqInt a[8], w = words(10), arr = array(4);

	section = "G9 aliasing";
	a[0] = I(stmt);
	a[1] = arr;
	a[2] = I(1);
	a[3] = w;
	a[4] = w;
	a[5] = wideProto();
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "header == limits");
	a[3] = limitsNew(0, 0, 0, 0);
	a[5] = a[4];
	EXPECT_FAIL(pStep, 6, a, PrimErrBadArgument, "wideProto == header");
	a[0] = I(stmt2);
	a[1] = fake_array(fakeArray, &w, 1);
	a[2] = fakeNil;
	a[3] = w;
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "info inside the values: a WordArray is no TEXT (glue-3)");
	a[1] = array(1);
	a[2] = barray("\0", 1);
	a[3] = a[2];
	EXPECT_FAIL(pBind, 4, a, PrimErrBadArgument, "info == kinds");
	a[0] = I(db);
	a[1] = wstr("SELECT 1");
	a[2] = I(0);
	a[3] = I(0);
	a[4] = I(0);
	a[5] = a[1];
	EXPECT_FAIL(pPrepare, 6, a, PrimErrBadArgument, "info == sql");
	release(db);
}


/*** G11 callbacks (Phase 2 SPEC 4.4, 4.5: the image's blocks through the callback kit) ***/

/* The image's side in C: the registry (blocks by tag, R-K5) and
   CallbackKitOperation>>run: (SPEC 4.3), which sends the primitive, and
   while it answers the op evaluates the request and sends it again */
typedef sqInt (*Block)(sqInt args);
static Block blocks[32];
static sqInt opClass;
static long kitRequests, kitUndelivered, kitBudget = -1;
static long kitNoMemory, kitNoRoom;     /* kit sends failed PrimErrNoMemory (never: the kit answers no room) */
static int closeNow;                    /* a block asks run: to close the op (its error unwinds the caller) */
static int kitResume;                   /* run: resumes a live op with primCallbackResume (the image's way, SPEC 4.6) */
static long kitResumes;                 /* the sends of primCallbackResume */
static const char *kitLabel = "";

extern unsigned sl_glue_kit_entries;
extern int cbk_core_on_kit_stack(void);

static int64_t
intOf(sqInt oop)
{
	return fake_is_int(oop) ? fake_int_value(oop) : INT64_MIN;
}

static sqInt
newOp(void)
{
	sqInt op = fake_new(opClass, 0);

	fake_set_slot(op, 0, I(0));
	fake_set_slot(op, 5, I(0));
	fake_set_slot(op, 7, I(0));
	fake_set_slot(op, 8, wideProto());
	return op;
}

/* run: of the op args[nargs - 1]; store: the destination the primitive
   writes (step's values).  Answers the last call's FakeAnswer; *closed when
   a block asked for the op's close (then the close's answer) */
static FakeAnswer runOp1(Primitive p, int nargs, sqInt *args, sqInt store, int *closed);

/* the ops of the runOp calls in progress, outermost first */
static sqInt kitRunning[64];
static int kitDepth;

static FakeAnswer
runOp(Primitive p, int nargs, sqInt *args, sqInt store, int *closed)
{
	FakeAnswer f;

	if (kitDepth < 64) {
		kitRunning[kitDepth] = args[nargs - 1];
	}
	kitDepth++;
	f = runOp1(p, nargs, args, store, closed);
	kitDepth--;
	return f;
}

static FakeAnswer
runOp1(Primitive p, int nargs, sqInt *args, sqInt store, int *closed)
{
	sqInt op = args[nargs - 1], reqArgs, answer, resume[2];
	FakeAnswer f;
	long sends = 0;
	int grown = 0;          /* the image collected and grew memory: the next send has room */
	int again = 0;          /* a send after the op's first one */

	if (closed) {
		*closed = 0;
	}
	if (getenv("GLUE_TRACE") != NULL) {
		static const char *last;

		if (last != kitLabel) {
			fprintf(stderr, "G11: %s\n", kitLabel);
			last = kitLabel;
		}
	}
	for (;;) {
		fake_allow_store(store);
		fake_allow_op(op);
		if (kitBudget >= 0 && !grown) {
			fake_set_budget((long)below((uint32_t)kitBudget + 1), PrimErrNoMemory);
		}
		grown = 0;
		if (again && kitResume && intOf(fake_slot(op, 0)) != 0) {
			/* a live op: the kit's resume, with the answer as its argument */
			resume[0] = op;
			resume[1] = fake_slot(op, 6);
			kitResumes++;
			f = fake_call(pCallbackResume, fakeNil, 2, resume);
		} else {
			f = fake_call(p, fakeNil, nargs, args);
		}
		again = 1;
		fake_set_budget(-1, PrimErrNoMemory);
		fake_allow_op(0);
		fake_allow_store(0);
		CHECK(f.protocolErrors == 0, "%s: protocol error: %s", kitLabel, fake_last_error());
		if (getenv("GLUE_TRACE") != NULL && sends % 100000 == 99999) {
			fprintf(stderr, "G11: %ld sends: returned %d, code %lld, value is op %d, id %lld, seq %lld/%lld, args %s, budget %ld\n",
			        sends + 1, f.returned, (long long)f.code, f.value == op, (long long)intOf(fake_slot(op, 0)),
			        (long long)intOf(fake_slot(op, 5)), (long long)intOf(fake_slot(op, 7)),
			        fake_is_int(fake_slot(op, 4)) ? "an Integer" : "an Array", kitBudget);
		}
		if (++sends > 2000000) {
			CHECK(0, "%s: run: does not end", kitLabel);
			return f;
		}
		if (!f.returned && f.code == PrimErrNoMemory && kitBudget >= 0) {
			kitNoMemory++;          /* the kit never fails so (cbk_return_no_room) */
			grown = sends % 4 == 0;
			continue;
		}
		if (!f.returned || f.value != op) {
			return f;
		}
		reqArgs = fake_slot(op, 4);
		if (fake_is_int(reqArgs)) {
			if (intOf(fake_slot(op, 0)) == 0) {
				kitNoRoom++;    /* a row of a finished op (or op.buffers) found no room: made fresh again */
				CHECK(intOf(fake_slot(op, 5)) == intOf(fake_slot(op, 7)) && fake_int_value(reqArgs) >= (1 << 20),
				      "%s: no room: the op fresh, %lld bytes", kitLabel, (long long)fake_int_value(reqArgs));
			} else {
				kitUndelivered++;       /* no room for the request: collect, grow, send again */
			}
			grown = 1;
			continue;
		}
		kitRequests++;
		answer = blocks[fake_int_value(fake_slot(op, 3))](reqArgs);
		if (closeNow) {
			sqInt one[1];

			closeNow = 0;
			one[0] = op;
			fake_allow_store(store);	/* (the aborted body may still write rows) */
			fake_allow_op(op);
			f = fake_call(pCallbackClose, fakeNil, 1, one);
			fake_allow_op(0);
			fake_allow_store(0);
			CHECK(f.protocolErrors == 0, "%s: close: protocol error: %s", kitLabel, fake_last_error());
			if (closed) {
				*closed = 1;
			}
			return f;
		}
		fake_set_slot(op, 6, answer);
		fake_set_slot(op, 7, fake_slot(op, 5));
	}
}

/* A prepare with an op: its answer (a handle, a code), -1000 - a failure */
static int64_t
kitPrepareRc(int64_t db, sqInt sql, sqInt info)
{
	sqInt a[7];
	FakeAnswer f;

	a[0] = I(db);
	a[1] = sql;
	a[2] = I(0);
	a[3] = I(0);
	a[4] = I(10000);
	a[5] = info;
	a[6] = newOp();
	f = runOp(pPrepare, 7, a, 0, NULL);
	return f.returned && fake_is_int(f.value) ? fake_int_value(f.value) : -1000 - f.code;
}

static int64_t
kitPrepare(int64_t db, const char *sql)
{
	int64_t h = kitPrepareRc(db, barray(sql, strlen(sql)), words(8));

	CHECK(isHandle(h), "%s: prepare of %s answers %lld", kitLabel, sql, (long long)h);
	return h;
}

/* One step with an op: the answer (or -1000 - the failure code, -2000 when
   a block closed the op), the rows appended to all at *n */
typedef struct {
	sqInt limits;
	int max;
	uint32_t header[10];
	int closed;
} KitStep;

static int64_t
kitStep1(int64_t stmt, KitStep *k, sqInt all, size_t *n)
{
	int64_t ncols = columns(stmt);
	sqInt a[7], values = array((size_t)(k->max * (ncols > 0 ? ncols : 1))), header = words(10);
	FakeAnswer f;
	uint32_t r;
	int64_t c;

	a[0] = I(stmt);
	a[1] = values;
	a[2] = I(k->max);
	a[3] = k->limits;
	a[4] = header;
	a[5] = wideProto();
	a[6] = newOp();
	f = runOp(pStep, 7, a, values, &k->closed);
	if (k->closed) {
		return -2000;
	}
	if (!f.returned) {
		return -1000 - f.code;
	}
	memcpy(k->header, W(header), sizeof k->header);
	for (r = 0; r < k->header[0]; r++) {
		for (c = 0; c < ncols; c++) {
			if (all != 0 && *n < fake_size(all)) {
				fake_set_slot(all, (*n)++, fake_slot(values, (size_t)(r * ncols + c)));
			}
		}
	}
	return fake_int_value(f.value);
}

/* Every row with ops, max rows per call (NEED_GC calls again): the last
   answer; the values in *rows (an Array of 4096), their count in *count,
   the calls in *calls */
static int64_t
kitStepAll(int64_t stmt, int max, sqInt limits, sqInt *rows, size_t *count, int *calls)
{
	KitStep k;
	sqInt all = array(4096);
	size_t n = 0;
	int64_t rc;
	int c = 0;

	memset(&k, 0, sizeof k);
	k.limits = limits;
	k.max = max;
	do {
		rc = kitStep1(stmt, &k, all, &n);
		c++;
	} while ((rc == 100 || rc == SL_NEED_GC) && c < 100000);
	if (rows) {
		*rows = all;
	}
	if (count) {
		*count = n;
	}
	if (calls) {
		*calls = c;
	}
	return rc;
}

static void
functionArgs(sqInt *a, int64_t db, const char *name, int nArg, int flags, int kind, int tag)
{
	a[0] = I(db);
	a[1] = bstr(name);
	a[2] = I(nArg);
	a[3] = I(flags);
	a[4] = I(kind);
	a[5] = I(tag);
}

static int64_t
createFunction(int64_t db, const char *name, int nArg, int flags, int kind, int tag)
{
	sqInt a[6];

	functionArgs(a, db, name, nArg, flags, kind, tag);
	return intAnswer(pCreateFunction, 6, a);
}

static int64_t
createCollation(int64_t db, const char *name, int tag)
{
	sqInt a[3];

	a[0] = I(db);
	a[1] = bstr(name);
	a[2] = I(tag);
	return intAnswer(pCreateCollation, 3, a);
}

static int64_t
setAuthorizer(int64_t db, int tag)
{
	sqInt a[2];

	a[0] = I(db);
	a[1] = I(tag);
	return intAnswer(pSetAuthorizer, 2, a);
}

static int64_t
setProgress(int64_t db, int ms, int tag)
{
	sqInt a[3];

	a[0] = I(db);
	a[1] = I(ms);
	a[2] = I(tag);
	return intAnswer(pSetProgress, 3, a);
}

static int64_t
nowUs(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* The blocks */

enum { T_ECHO = 1, T_DOUBLE, T_ANSWER, T_SUM, T_REV, T_AUTH, T_PROGRESS, T_NESTED, T_SLEEP, T_BUSY, T_ABORT,
       T_BAD, T_INNER, T_CLOSE_OUTER, T_SORTIT };

static sqInt
blockEcho(sqInt args)
{
	return fake_slot(args, 0);
}

static sqInt
blockDouble(sqInt args)
{
	return I(2 * intOf(fake_slot(args, 0)));
}

/* answer(i): a value of each kind the image may answer */
static sqInt
blockAnswer(sqInt args)
{
	static const uint8_t big[8] = { 0, 0, 0, 0, 0, 0, 0, 0x40 };    /* 2^62 */
	static const uint8_t min[8] = { 0, 0, 0, 0, 0, 0, 0, 0x80 };    /* 2^63 */
	static const uint32_t wide[2] = { 0x4E2D, 'x' };

	switch (intOf(fake_slot(args, 0))) {
	case 0: return fakeNil;
	case 1: return fakeTrueObject;
	case 2: return fakeFalseObject;
	case 3: return fake_large(big, 8, 0);
	case 4: return fake_large(min, 8, 1);
	case 5: return fake_boxed_float(1.0e300);
	case 6: return fake_small_float(1.5);
	case 7: return fake_bytes(fakeByteString, "\xe9t\xe9", 3);
	case 8: return wstrU(wide, 2);
	case 9: return barray("\0\x01\xff", 3);
	default: return I(-7);
	}
}

/* mysum / wsum: the accumulators by group id, as sqlite.st keeps them */
static int64_t sumIds[64], sumValues[64];
static long sumSteps, sumFinals;

static int
sumSlot(int64_t id)
{
	int i;

	for (i = 0; i < 64; i++) {
		if (sumIds[i] == id) {
			return i;
		}
	}
	for (i = 0; i < 64; i++) {
		if (sumIds[i] == 0) {
			sumIds[i] = id;
			sumValues[i] = 0;
			return i;
		}
	}
	return 0;
}

static sqInt
blockSum(sqInt args)
{
	int64_t what = intOf(fake_slot(args, 0)), id = intOf(fake_slot(args, 1));
	int slot;

	CHECK(fake_size(args) == (what == SL_AGG_STEP || what == SL_AGG_INVERSE ? 3u : 2u), "aggregate request of %zu",
	      fake_size(args));
	if (id == 0) {
		return I(0);            /* a group without rows */
	}
	slot = sumSlot(id);
	switch (what) {
	case SL_AGG_STEP: sumSteps++; sumValues[slot] += intOf(fake_slot(args, 2)); return fakeNil;
	case SL_AGG_INVERSE: sumValues[slot] -= intOf(fake_slot(args, 2)); return fakeNil;
	case SL_AGG_VALUE: return I(sumValues[slot]);
	default: sumFinals++; sumIds[slot] = 0; return I(sumValues[slot]);
	}
}

/* rev: the order of the reversed strings */
static sqInt
blockRev(sqInt args)
{
	sqInt a = fake_slot(args, 0), b = fake_slot(args, 1);
	size_t na = fake_size(a), nb = fake_size(b), i;
	const uint8_t *pa = fake_body(a), *pb = fake_body(b);

	for (i = 0; i < na && i < nb; i++) {
		if (pa[na - 1 - i] != pb[nb - 1 - i]) {
			return I(pa[na - 1 - i] < pb[nb - 1 - i] ? -5 : 5);
		}
	}
	return I(na < nb ? -1 : na > nb);
}

/* the authorizer: deny column 'secret', ignore column 'hidden' (SQLITE_READ 20) */
static long authCalls;
static sqInt
blockAuth(sqInt args)
{
	sqInt column = fake_slot(args, 2);

	authCalls++;
	CHECK(fake_size(args) == 5, "authorizer request of %zu", fake_size(args));
	if (intOf(fake_slot(args, 0)) == 20 && isString(column, "secret")) {
		return I(SL_AUTH_DENY);
	}
	if (intOf(fake_slot(args, 0)) == 20 && isString(column, "hidden")) {
		return I(SL_AUTH_IGNORE);
	}
	return I(SL_AUTH_OK);
}

static long progressCalls;
static int progressGoOn = 1;
static int64_t progressLastUs;
static sqInt
blockProgress(sqInt args)
{
	progressCalls++;
	progressLastUs = intOf(fake_slot(args, 0));
	return progressGoOn ? fakeTrueObject : fakeFalseObject;
}

/* nested: the block runs statements on the connection of the outer one */
static int64_t nestedDb, nestedHeavy;
static long nestedRuns;
static int64_t nestedTimeoutAnswer;
static sqInt
blockNested(sqInt args)
{
	int64_t stmt = prepare(nestedDb, "SELECT max(x) FROM t");
	sqInt rows;
	size_t n = 0;

	nestedRuns++;
	stepAll(stmt, 4, 0, &rows, &n);
	release(stmt);
	/* a heavy one with its own 20 ms deadline: it times out, the outer
	   statement does not */
	if (nestedHeavy) {
		KitStep k;

		memset(&k, 0, sizeof k);
		k.limits = limitsNew(0, 20, 0, 0);
		k.max = 4;
		nestedTimeoutAnswer = kitStep1(nestedHeavy, &k, 0, NULL);
	}
	return n == 1 ? I(intOf(fake_slot(args, 0)) + intOf(fake_slot(rows, 0))) : fakeNil;
}

static int64_t sleepUs;
static sqInt
blockSleep(sqInt args)
{
	usleep((useconds_t)sleepUs);
	return fake_slot(args, 0);
}

/* busy: what R-K6 refuses while the op of busyStmt waits on this block */
static int64_t busyStmt, busyDb;
static sqInt busyCodes[8];
static sqInt
blockBusy(sqInt args)
{
	sqInt a[6];

	a[0] = I(busyStmt);
	busyCodes[0] = failureOf(pRelease, 1, a);
	a[1] = fakeFalseObject;
	busyCodes[1] = failureOf(pReset, 2, a);
	a[0] = I(busyDb);
	busyCodes[2] = failureOf(pRelease, 1, a);
	busyCodes[3] = failureOf(pReleaseAll, 0, a);
	a[0] = I(busyStmt);
	a[1] = array(4);
	a[2] = I(1);
	a[3] = limitsNew(0, 0, 0, 0);
	a[4] = words(10);
	a[5] = wideProto();
	busyCodes[4] = failureOf(pStep, 6, a);
	busyCodes[5] = shutdown();
	return fake_slot(args, 0);
}

/* abort: a collation whose block fails (run: closes the op) at its
   abortAfter-th comparison; the others compare the lengths */
static long abortAfter, abortSeen;
static sqInt
blockAbort(sqInt args)
{
	if (++abortSeen == abortAfter) {
		closeNow = 1;
	}
	return I((sqInt)fake_size(fake_slot(args, 0)) - (sqInt)fake_size(fake_slot(args, 1)));
}

static sqInt
blockBad(sqInt args)
{
	(void)args;
	return fake_new(fakeFraction, 0);
}

/* inner: a nested op on another statement, whose function calls back too */
static int64_t innerStmt;
static long innerRows;
static sqInt
blockInner(sqInt args)
{
	sqInt rows;
	size_t n = 0;
	int64_t rc = kitStepAll(innerStmt, 2, limitsNew(0, 0, 0, 0), &rows, &n, NULL);

	CHECK(rc == 101 && n == 3, "%s: the inner op answers %lld with %zu rows", kitLabel, (long long)rc, n);
	innerRows += (long)n;
	return I(intOf(fake_slot(args, 0)) + (n == 3 ? intOf(fake_slot(rows, 2)) : 0));
}

/* sortit: its argument; at its second call, the sort of an inner statement
   whose collation's block closes its op (abortAfter 5), so that the sorter's
   zeros call sqlite3_interrupt, which interrupts the outer statement too
   (agy u6 A3's interrupt path, untested until agy's w4 review) */
static int64_t sortStmt;
static long sortitCalls;
static sqInt
blockSortit(sqInt args)
{
	KitStep k;
	int64_t rc;

	if (++sortitCalls == 2) {
		abortAfter = 5;
		abortSeen = 0;
		memset(&k, 0, sizeof k);
		k.limits = limitsNew(0, 0, 0, 0);
		k.max = 1;
		rc = kitStep1(sortStmt, &k, 0, NULL);
		CHECK(rc == -2000 && k.closed && abortSeen == 5, "%s: the inner sort's op closed (%lld)", kitLabel, (long long)rc);
		abortAfter = 1000000000;
	}
	return fake_slot(args, 0);
}

/* closeOuter: inside the inner op's block (nested in an outer op of the
   same connection), the outer op's close: refused while the inner one is
   live (the kit's LIFO group of the connection) */
static sqInt closeOuterCode, closeOuterValue, closeInnerOp;
static long closeOuterCalls;
static sqInt
blockCloseOuter(sqInt args)
{
	sqInt one[1];
	FakeAnswer f;

	closeOuterCalls++;
	if (kitDepth >= 2 && closeOuterCalls == 2) {
		one[0] = kitRunning[0];
		f = fake_call(pCallbackClose, fakeNil, 1, one);
		closeOuterCode = f.returned ? 0 : f.code;
		closeOuterValue = f.returned ? f.value : 0;
		closeInnerOp = kitRunning[kitDepth - 1];
	}
	return fake_slot(args, 0);
}

static void
checkCallbacks(void)
{
	int64_t db, stmt, stmt2, rc, t0;
	sqInt rows, a[7], op, info;
	size_t n, i;
	int calls;
	unsigned entries, interrupts0;
	KitStep k;
	FakeAnswer f;

	section = kitResume ? "G11 callbacks (resumes)" : "G11 callbacks";
	/* (the counters of the blocks start again: this runs twice) */
	interrupts0 = sl_test_interrupts();
	memset(sumIds, 0, sizeof sumIds);
	memset(sumValues, 0, sizeof sumValues);
	sumSteps = sumFinals = authCalls = progressCalls = nestedRuns = innerRows = abortAfter = abortSeen = closeOuterCalls = 0;
	progressGoOn = 1;
	opClass = fake_class("CallbackKitOperation", 1, 11);
	blocks[T_ECHO] = blockEcho;
	blocks[T_DOUBLE] = blockDouble;
	blocks[T_ANSWER] = blockAnswer;
	blocks[T_SUM] = blockSum;
	blocks[T_REV] = blockRev;
	blocks[T_AUTH] = blockAuth;
	blocks[T_PROGRESS] = blockProgress;
	blocks[T_NESTED] = blockNested;
	blocks[T_SLEEP] = blockSleep;
	blocks[T_BUSY] = blockBusy;
	blocks[T_ABORT] = blockAbort;
	blocks[T_BAD] = blockBad;
	blocks[T_INNER] = blockInner;
	blocks[T_CLOSE_OUTER] = blockCloseOuter;
	blocks[T_SORTIT] = blockSortit;
	sortitCalls = 0;
	fake_set_kit_probe(cbk_core_on_kit_stack);

	/* the backend, from the kit's primCallbackInfo */
	info = answerOf(pCallbackInfo, 0, NULL);
	CHECK(fake_size(info) == 8 && isString(fake_slot(info, 0), "coroutine") && intOf(fake_slot(info, 2)) == 64
	      && fake_size(fake_slot(info, 5)) == 2, "primCallbackInfo: the coroutine backend, SQLite's 2 kinds");
	CHECK(isString(fake_slot(fake_slot(fake_slot(info, 5), 0), 0), "SQLite step")
	      && intOf(fake_slot(fake_slot(fake_slot(info, 5), 0), 1)) == (4 << 20), "the step's kind: 4 MiB");

	/* DC-6: a connection without callbacks takes today's path, whatever op it is given */
	kitLabel = "no callbacks";
	db = memory();
	RUN(db, "CREATE TABLE t(x INTEGER, s TEXT)");
	RUN(db, "INSERT INTO t VALUES (1, 'b'), (2, 'a'), (3, 'c')");
	entries = sl_glue_kit_entries;
	stmt = kitPrepare(db, "SELECT x FROM t ORDER BY x");
	op = newOp();
	a[0] = I(stmt);
	a[1] = array(4);
	a[2] = I(4);
	a[3] = limitsNew(0, 0, 0, 0);
	a[4] = words(10);
	a[5] = wideProto();
	a[6] = op;
	f = callStore(pStep, 7, a, a[1]);
	CHECK(f.returned && intOf(f.value) == 101 && W(a[4])[0] == 3 && intOf(fake_slot(a[1], 2)) == 3,
	      "the old path's rows with an op given");
	CHECK(intOf(fake_slot(op, 0)) == 0 && fake_slot(op, 2) == fakeNil, "the op is untouched");
	CHECK(sl_glue_kit_entries == entries, "kit entries: %u", sl_glue_kit_entries - entries);
	release(stmt);

	/* functions: values both ways (SPEC 4.3, slCallback.c) */
	kitLabel = "values";
	CHECK(createFunction(db, "echo", 1, 0, SL_FUNC_SCALAR, T_ECHO) == 0, "create echo");
	CHECK(createFunction(db, "dbl", 1, SL_FUNC_DETERMINISTIC, SL_FUNC_SCALAR, T_DOUBLE) == 0, "create dbl");
	CHECK(createFunction(db, "answer", 1, 0, SL_FUNC_SCALAR, T_ANSWER) == 0, "create answer");
	functionArgs(a, db, "INSTR", 2, 0, SL_FUNC_SCALAR, T_ECHO);
	EXPECT_FAIL(pCreateFunction, 6, a, PrimErrBadArgument, "instr(X,Y) stays the plugin's");
	functionArgs(a, db, "replace", 3, 0, SL_FUNC_SCALAR, 0);
	EXPECT_FAIL(pCreateFunction, 6, a, PrimErrBadArgument, "replace(X,Y,Z) is not removed");
	RUN(db, "CREATE TABLE v(v)");
	RUN(db, "INSERT INTO v VALUES (1), (-9223372036854775808), (1152921504606846976), (2.5), ('abc'),"
	        " ('\xc3\xa9t\xc3\xa9'), ('\xe4\xb8\xadx'), (x'00ff'), (NULL), ('')");
	{
		sqInt plain, echoed;
		size_t np = 0, ne = 0;

		stmt = prepare(db, "SELECT v FROM v");
		stepAll(stmt, 16, 0, &plain, &np);
		release(stmt);
		stmt = kitPrepare(db, "SELECT echo(v) FROM v");
		rc = kitStepAll(stmt, 3, limitsNew(0, 0, 0, 0), &echoed, &ne, &calls);
		release(stmt);
		CHECK(rc == 101 && np == 10 && ne == 10, "echo: %lld, %zu rows", (long long)rc, ne);
		for (i = 0; i < np && i < ne; i++) {
			sqInt x = fake_slot(plain, i), y = fake_slot(echoed, i);

			CHECK(fake_class_of(x) == fake_class_of(y)
			      && (fake_is_int(x) ? x == y : fake_is_float(x) ? fake_float_value(x) == fake_float_value(y)
			          : x == fakeNil ? y == fakeNil : fake_body_bytes(x) == fake_body_bytes(y)
			            && memcmp(fake_body(x), fake_body(y), fake_body_bytes(x)) == 0),
			      "echo of value %zu (%s)", i, fake_class_name(fake_class_of(x)));
		}
	}
	stmt = kitPrepare(db, "SELECT dbl(x) FROM t ORDER BY x");
	rc = kitStepAll(stmt, 2, limitsNew(0, 0, 0, 0), &rows, &n, &calls);
	release(stmt);
	CHECK(rc == 101 && n == 3 && intOf(fake_slot(rows, 2)) == 6 && calls == 2, "dbl: %lld %zu %d", (long long)rc, n, calls);
	stmt = kitPrepare(db, "SELECT answer(0), answer(1), answer(2), answer(3), answer(4), answer(5), answer(6),"
	                      " answer(7), answer(8), answer(9), typeof(answer(7)), typeof(answer(9)),"
	                      " answer(3) = 4611686018427387904, answer(4) = -9223372036854775808");
	rc = kitStepAll(stmt, 1, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
	release(stmt);
	CHECK(rc == 101 && n == 14, "answer: %lld %zu", (long long)rc, n);
	if (n == 14) {
		static const uint8_t ete[] = { 0xe9, 't', 0xe9 };
		static const uint32_t wide[2] = { 0x4E2D, 'x' };

		CHECK(fake_slot(rows, 0) == fakeNil && intOf(fake_slot(rows, 1)) == 1 && intOf(fake_slot(rows, 2)) == 0,
		      "nil, true, false");
		CHECK(fake_float_value(fake_slot(rows, 5)) == 1.0e300 && fake_float_value(fake_slot(rows, 6)) == 1.5, "floats");
		CHECK(isBytesOf(fake_slot(rows, 7), fakeByteString, ete, 3), "a ByteString answer reads back");
		CHECK(isWide(fake_slot(rows, 8), wide, 2), "a WideString answer reads back");
		CHECK(isBytesOf(fake_slot(rows, 9), fakeByteArray, "\0\x01\xff", 3), "a ByteArray answer reads back");
		CHECK(isString(fake_slot(rows, 10), "text") && isString(fake_slot(rows, 11), "blob"), "text and blob");
		CHECK(intOf(fake_slot(rows, 12)) == 1 && intOf(fake_slot(rows, 13)) == 1, "the int64 limits");
	}
	/* raw text mode: text arguments arrive as ByteArrays */
	stmt = kitPrepare(db, "SELECT echo(s) FROM t WHERE x = 2");
	rc = kitStepAll(stmt, 1, limitsNew(0, 0, SL_TEXT_RAW, 0), &rows, &n, NULL);
	release(stmt);
	CHECK(rc == 101 && n == 1 && isBytesOf(fake_slot(rows, 0), fakeByteArray, "a", 1), "raw mode: a ByteArray");

	/* a callback outside an operation (the 6-argument step): an error */
	stmt = prepare(db, "SELECT echo(1)");
	rc = stepAll(stmt, 1, 0, NULL, NULL);
	release(stmt);
	CHECK(rc == 1, "a function without an op: SQLITE_ERROR, not %lld", (long long)rc);

	/* DC-28: DIRECTONLY unless innocuous */
	kitLabel = "directonly";
	RUN(db, "CREATE VIEW vw AS SELECT echo(x) AS e FROM t");
	rc = kitPrepareRc(db, barray("SELECT e FROM vw", 16), words(8));
	if (isHandle(rc)) {
		stmt = rc;
		rc = kitStepAll(stmt, 4, limitsNew(0, 0, 0, 0), NULL, NULL, NULL);
		release(stmt);
	}
	CHECK(rc == 1, "a view calling a DIRECTONLY function fails: %lld", (long long)rc);
	CHECK(createFunction(db, "echo", 1, SL_FUNC_INNOCUOUS, SL_FUNC_SCALAR, T_ECHO) == 0, "echo innocuous");
	stmt = kitPrepare(db, "SELECT e FROM vw ORDER BY e");
	rc = kitStepAll(stmt, 4, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
	release(stmt);
	CHECK(rc == 101 && n == 3 && intOf(fake_slot(rows, 0)) == 1, "an innocuous one may: %lld", (long long)rc);

	/* aggregates across batch ends, and a window function (DC-33) */
	kitLabel = "aggregates";
	RUN(db, "CREATE TABLE g(k INTEGER, x INTEGER)");
	RUN(db, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 300) INSERT INTO g SELECT i % 7, i FROM c");
	CHECK(createFunction(db, "mysum", 1, 0, SL_FUNC_AGGREGATE, T_SUM) == 0, "create mysum");
	CHECK(createFunction(db, "wsum", 1, 0, SL_FUNC_WINDOW, T_SUM) == 0, "create wsum");
	{
		sqInt want, got;
		size_t nw = 0, ng = 0;

		stmt = prepare(db, "SELECT k, sum(x) FROM g GROUP BY k ORDER BY k");
		stepAll(stmt, 16, 0, &want, &nw);
		release(stmt);
		stmt = kitPrepare(db, "SELECT k, mysum(x) FROM g GROUP BY k ORDER BY k");
		rc = kitStepAll(stmt, 1, limitsNew(0, 0, 0, 0), &got, &ng, &calls);
		release(stmt);
		CHECK(rc == 101 && ng == 14 && nw == 14 && calls == 8, "GROUP BY, 1 row per call: %lld %zu %d", (long long)rc, ng, calls);
		for (i = 0; i < ng && i < nw; i++) {
			CHECK(intOf(fake_slot(want, i)) == intOf(fake_slot(got, i)), "group value %zu", i);
		}
		CHECK(sumSteps == 300 && sumFinals == 7, "%ld steps, %ld finals", sumSteps, sumFinals);
		stmt = prepare(db, "SELECT x, sum(x) OVER (ORDER BY x ROWS BETWEEN 2 PRECEDING AND CURRENT ROW) FROM g ORDER BY x");
		stepAll(stmt, 64, 0, &want, &nw);
		release(stmt);
		stmt = kitPrepare(db, "SELECT x, wsum(x) OVER (ORDER BY x ROWS BETWEEN 2 PRECEDING AND CURRENT ROW) FROM g ORDER BY x");
		rc = kitStepAll(stmt, 7, limitsNew(0, 0, 0, 0), &got, &ng, NULL);
		release(stmt);
		CHECK(rc == 101 && ng == 600 && nw == 600, "window: %lld %zu", (long long)rc, ng);
		for (i = 0; i < ng && i < nw; i++) {
			if (intOf(fake_slot(want, i)) != intOf(fake_slot(got, i))) {
				CHECK(0, "window value %zu", i);
				break;
			}
		}
	}
	/* an aggregate over no row: final with group 0 */
	stmt = kitPrepare(db, "SELECT mysum(x) FROM g WHERE x < 0");
	rc = kitStepAll(stmt, 1, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
	release(stmt);
	CHECK(rc == 101 && n == 1 && intOf(fake_slot(rows, 0)) == 0, "the final of an empty group");

	/* collations */
	kitLabel = "collations";
	CHECK(createCollation(db, "rev", T_REV) == 0, "create rev");
	RUN(db, "CREATE TABLE c(s TEXT)");
	RUN(db, "INSERT INTO c VALUES ('ab'), ('ba'), ('ca'), ('zz'), ('a'), ('b')");
	stmt = kitPrepare(db, "SELECT s FROM c ORDER BY s COLLATE rev");
	rc = kitStepAll(stmt, 2, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
	release(stmt);
	CHECK(rc == 101 && n == 6 && isString(fake_slot(rows, 0), "a") && isString(fake_slot(rows, 1), "ba")
	      && isString(fake_slot(rows, 2), "ca") && isString(fake_slot(rows, 3), "b") && isString(fake_slot(rows, 4), "ab")
	      && isString(fake_slot(rows, 5), "zz"), "ORDER BY s COLLATE rev");

	/* the authorizer (after the plugin's own) */
	kitLabel = "authorizer";
	RUN(db, "CREATE TABLE au(plain, secret, hidden)");
	RUN(db, "INSERT INTO au VALUES (1, 2, 3)");
	CHECK(setAuthorizer(db, T_AUTH) == 0, "set the authorizer");
	rc = kitPrepareRc(db, barray("SELECT secret FROM au", 21), words(8));
	CHECK(rc == 23 && authCalls > 0, "a denied column: SQLITE_AUTH, not %lld", (long long)rc);
	stmt = kitPrepare(db, "SELECT plain, hidden FROM au");
	rc = kitStepAll(stmt, 1, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
	release(stmt);
	CHECK(rc == 101 && n == 2 && intOf(fake_slot(rows, 0)) == 1 && fake_slot(rows, 1) == fakeNil, "an ignored column reads NULL");
	/* the prepare's info made read-only after the last resume's check, so
	   that only the end of the operation sees it (no Smalltalk can do it:
	   the fake VM's delayed immutability): the prepare fails
	   PrimErrBadArgument, its op keeps its id, and the statement SQLite made
	   is released, the image never getting its handle (agy u6 A5, untested
	   until agy's w4 review) */
	{
		sqInt a7[7], info8;
		uint64_t st0[SL_STAT_SLOTS], st1[SL_STAT_SLOTS];
		long m = authCalls;
		FakeAnswer f8;
		int64_t h8;

		h8 = kitPrepareRc(db, barray("SELECT plain FROM au", 20), words(8));
		m = authCalls - m;
		CHECK(isHandle(h8) && m > 0, "the authorizer asked %ld times", m);
		if (isHandle(h8)) {
			release(h8);
		}
		sl_stats(st0);
		info8 = words(8);
		a7[0] = I(db);
		a7[1] = barray("SELECT plain FROM au", 20);
		a7[2] = I(0);
		a7[3] = I(0);
		a7[4] = I(10000);
		a7[5] = info8;
		a7[6] = newOp();
		fake_set_immutable_after(info8, 1 + m);    /* the first send's check and one per resume */
		f8 = runOp(pPrepare, 7, a7, 0, NULL);
		sl_stats(st1);
		CHECK(!f8.returned && f8.code == PrimErrBadArgument && intOf(fake_slot(a7[6], 0)) != 0 && sl_test_live_ops() == 0
		      && st1[SL_STAT_STATEMENTS] == st0[SL_STAT_STATEMENTS] && W(info8)[2] == 0,
		      "info read-only at the end: PrimErrBadArgument (%lld), the op's id kept, no statement left (%llu -> %llu)",
		      (long long)f8.code, (unsigned long long)st0[SL_STAT_STATEMENTS], (unsigned long long)st1[SL_STAT_STATEMENTS]);
	}
	CHECK(prepare(db, "SELECT plain FROM au") == 23, "outside an op the authorizer denies");
	a[0] = I(db);
	a[1] = bstr("main");
	a[2] = bstr("au");
	a[3] = bstr("plain");
	a[4] = I(1);
	a[5] = fakeFalseObject;
	rc = intAnswer(pBlobOpen, 6, a);
	CHECK(!isHandle(rc) && rc != 0, "a blob open with an authorizer block: refused (%lld)", (long long)rc);
	CHECK(setAuthorizer(db, 0) == 0, "remove the authorizer");
	CHECK(intOf(value1(db, "SELECT secret FROM au", 0)) == 2, "without it");

	/* the progress block */
	kitLabel = "progress";
	CHECK(setProgress(db, 1, T_PROGRESS) == 0, "set the progress block");
	stmt = kitPrepare(db, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 2000000) SELECT count(*) FROM c");
	progressCalls = 0;
	rc = kitStepAll(stmt, 1, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
	CHECK(rc == 101 && n == 1 && intOf(fake_slot(rows, 0)) == 2000000 && progressCalls > 0 && progressLastUs > 0,
	      "the block runs and answers true: %lld, %ld calls", (long long)rc, progressCalls);
	progressGoOn = 0;
	progressCalls = 0;
	rc = kitStepAll(stmt, 1, limitsNew(0, 0, 0, 0), NULL, NULL, NULL);
	CHECK(rc == 9 && progressCalls == 1, "false interrupts: %lld after %ld calls", (long long)rc, progressCalls);
	progressGoOn = 1;
	progressCalls = 0;
	CHECK(stepAll(stmt, 1, 0, NULL, NULL) == 101 && progressCalls == 0, "no op, no progress block");
	release(stmt);
	CHECK(setProgress(db, 0, 0) == 0, "remove the progress block");

	/* nested statements on the same connection, both deadlines intact (DC-30) */
	kitLabel = "nested";
	nestedDb = db;
	CHECK(createFunction(db, "nest", 1, 0, SL_FUNC_SCALAR, T_NESTED) == 0, "create nest");
	nestedHeavy = kitPrepare(db, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c) SELECT dbl(count(*)) FROM c");
	stmt = kitPrepare(db, "SELECT nest(x) FROM t ORDER BY x");
	t0 = nowUs();
	rc = kitStepAll(stmt, 4, limitsNew(0, 50, 0, 0), &rows, &n, &calls);
	CHECK(rc == 101 && n == 3 && calls == 1 && intOf(fake_slot(rows, 2)) == 6 && nestedRuns == 3,
	      "the outer statement ends (%lld, %zu rows, %d calls) after %lld ms in the image, with a 50 ms timeout",
	      (long long)rc, n, calls, (long long)((nowUs() - t0) / 1000));
	CHECK(nestedTimeoutAnswer == -1, "the inner one timed out on its own 20 ms deadline: %lld", (long long)nestedTimeoutAnswer);
	CHECK(nowUs() - t0 > 55000, "the image ran for more than the outer timeout");
	release(stmt);
	release(nestedHeavy);
	nestedHeavy = 0;
	/* the outer deadline still cuts SQLite's own time after nested statements */
	stmt = kitPrepare(db, "SELECT nest(x), (WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c) SELECT count(*) FROM c) FROM t");
	rc = kitStepAll(stmt, 1, limitsNew(0, 30, 0, 0), NULL, NULL, NULL);
	release(stmt);
	CHECK(rc == -1, "the outer timeout still fires: %lld", (long long)rc);

	/* nested ops: an op of another statement inside a callback */
	kitLabel = "nested ops";
	innerStmt = kitPrepare(db, "SELECT dbl(x) FROM t ORDER BY x");
	CHECK(createFunction(db, "inner", 1, 0, SL_FUNC_SCALAR, T_INNER) == 0, "create inner");
	stmt = kitPrepare(db, "SELECT inner(x) FROM t ORDER BY x");
	rc = kitStepAll(stmt, 2, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
	release(stmt);
	release(innerStmt);
	CHECK(rc == 101 && n == 3 && intOf(fake_slot(rows, 2)) == 9 && innerRows == 9, "nested ops: %lld", (long long)rc);

	/* the close of an outer op while an op nested in it on the same
	   connection is live is refused (the statements must unwind innermost
	   first); both run on to their ends */
	kitLabel = "non-LIFO close";
	CHECK(createFunction(db, "closeouter", 1, 0, SL_FUNC_SCALAR, T_CLOSE_OUTER) == 0, "create closeouter");
	innerStmt = kitPrepare(db, "SELECT closeouter(x) FROM t ORDER BY x");
	innerRows = 0;
	stmt = kitPrepare(db, "SELECT inner(x) FROM t ORDER BY x");
	rc = kitStepAll(stmt, 4, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
	release(stmt);
	release(innerStmt);
	CHECK(closeOuterCalls >= 2 && closeOuterCode == PrimErrInappropriate && closeOuterValue == 0,
	      "the outer op's close is refused: code %lld", (long long)closeOuterCode);
	CHECK(rc == 101 && n == 3 && intOf(fake_slot(rows, 2)) == 6 && innerRows == 9,
	      "both statements ran on to their ends: %lld, %zu rows", (long long)rc, n);
	CHECK(closeInnerOp != 0 && intOf(fake_slot(closeInnerOp, 0)) == 0, "the inner op finished (fresh again)");

	/* DC-31: a 1-row-per-call timeout excludes a 200 ms block; the slice counts wall time */
	kitLabel = "two clocks";
	CHECK(createFunction(db, "slow", 1, 0, SL_FUNC_SCALAR, T_SLEEP) == 0, "create slow");
	sleepUs = 200000;
	stmt = kitPrepare(db, "SELECT slow(x) FROM t");      /* (ORDER BY would call it for every row first) */
	memset(&k, 0, sizeof k);
	k.limits = limitsNew(0, 100, 0, 0);
	k.max = 1;
	rc = kitStep1(stmt, &k, 0, NULL);
	CHECK(rc == 100 && k.header[0] == 1 && k.header[2] < 100000,
	      "a 200 ms block, a 100 ms timeout: %lld, %u rows, %u us in SQLite", (long long)rc, k.header[0], k.header[2]);
	k.limits = limitsNew(50, 100, 0, 0);
	k.max = 4;
	rc = kitStep1(stmt, &k, 0, NULL);
	CHECK(rc == 100 && k.header[0] == 1 && (k.header[1] & SL_FETCH_SLICE) != 0,
	      "the 50 ms slice ends the batch after the 200 ms block's row: %lld, %u rows, flags %u", (long long)rc,
	      k.header[0], k.header[1]);
	sleepUs = 2000;
	k.limits = limitsNew(1, 0, 0, 0);
	rc = kitStep1(stmt, &k, 0, NULL);
	CHECK(rc == 100 && k.header[0] == 1 && (k.header[1] & SL_FETCH_SLICE) != 0, "INCOMPLETE mid-op (a 1 ms slice)");
	release(stmt);

	/* R-K6: what a waiting op makes busy */
	kitLabel = "busy";
	CHECK(createFunction(db, "busy", 1, 0, SL_FUNC_SCALAR, T_BUSY) == 0, "create busy");
	stmt = kitPrepare(db, "SELECT busy(x) FROM t");
	busyStmt = stmt;
	busyDb = db;
	rc = kitStepAll(stmt, 4, limitsNew(0, 0, 0, 0), NULL, &n, NULL);
	CHECK(rc == 101 && n == 3, "busy: %lld", (long long)rc);
	CHECK(busyCodes[0] == PrimErrInappropriate && busyCodes[1] == PrimErrInappropriate
	      && busyCodes[2] == PrimErrInappropriate && busyCodes[3] == PrimErrInappropriate
	      && busyCodes[4] == PrimErrInappropriate,
	      "release, reset, release of the connection, release-all, step: %lld %lld %lld %lld %lld",
	      (long long)busyCodes[0], (long long)busyCodes[1], (long long)busyCodes[2], (long long)busyCodes[3],
	      (long long)busyCodes[4]);
	CHECK(busyCodes[5] == 0, "unload refused while the op waits");
	CHECK(release(stmt), "the statement is released once its op ended");

	/* a bad answer, a wrong op, a closed op */
	kitLabel = "protocol";
	CHECK(createFunction(db, "bad", 1, 0, SL_FUNC_SCALAR, T_BAD) == 0, "create bad");
	stmt = kitPrepare(db, "SELECT bad(x) FROM t");
	stmt2 = kitPrepare(db, "SELECT x FROM t");
	op = newOp();
	a[0] = I(stmt);
	a[1] = array(4);
	a[2] = I(4);
	a[3] = limitsNew(0, 0, 0, 0);
	a[4] = words(10);
	a[5] = wideProto();
	a[6] = op;
	f = runOp(pStep, 7, a, a[1], NULL);
	CHECK(!f.returned && f.code == PrimErrCallbackError, "a bad answer: callback error, not %lld", (long long)f.code);
	a[0] = I(stmt2);
	fake_allow_op(op);
	f = fake_call(pStep, fakeNil, 7, a);
	fake_allow_op(0);
	CHECK(!f.returned && f.code == PrimErrInappropriate, "the op of another statement: %lld", (long long)f.code);
	{
		sqInt one[1];

		one[0] = op;
		fake_allow_op(op);
		f = fake_call(pCallbackClose, fakeNil, 1, one);
		CHECK(f.returned && fake_is_int(f.value), "close answers the body's result");
		f = fake_call(pCallbackClose, fakeNil, 1, one);
		fake_allow_op(0);
		CHECK(f.returned && f.value == fakeNil, "close is idempotent");
	}
	a[0] = I(stmt);
	fake_allow_op(op);
	f = fake_call(pStep, fakeNil, 7, a);
	fake_allow_op(0);
	CHECK(!f.returned && f.code == PrimErrNotFound, "a closed op's id: not found, not %lld", (long long)f.code);
	rc = kitStepAll(stmt2, 4, limitsNew(0, 0, 0, 0), NULL, &n, NULL);
	CHECK(rc == 101 && n == 3, "the connection works on");
	release(stmt);
	release(stmt2);

	/* NEED_GC and requests that cannot be made, mid-op (random allocation budgets) */
	kitLabel = "allocation";
	{
		int round;

		for (round = 0; round < 40; round++) {
			sqInt got;
			size_t ng = 0, mark = fake_mark();      /* (fake_call scans every object) */

			stmt = kitPrepare(db, "SELECT dbl(t.x), echo(t.s), t.x FROM g, t ORDER BY 3, g.x LIMIT 40");
			kitBudget = 1 + round % 6;
			rc = kitStepAll(stmt, 5, limitsNew(0, 0, 0, 0), &got, &ng, NULL);
			kitBudget = -1;
			release(stmt);
			CHECK(rc == 101 && ng == 120, "round %d: %lld, %zu values", round, (long long)rc, ng);
			for (i = 0; i + 2 < ng; i += 3) {
				if (intOf(fake_slot(got, i)) != 2 * intOf(fake_slot(got, i + 2))) {
					CHECK(0, "round %d: row %zu", round, i / 3);
					break;
				}
			}
			fake_release(mark);
		}
		CHECK(kitUndelivered > 0, "requests made again on the VM's stack: %ld", kitUndelivered);
		CHECK(kitNoRoom > 0, "rows without room: the op answered fresh for the image to make room: %ld", kitNoRoom);
		CHECK(kitNoMemory == 0, "no kit send failed with PrimErrNoMemory: %ld", kitNoMemory);
	}

	/* a collation abort: the progress path stops the statement, a second
	   statement of the connection runs on (critique finding 37) */
	kitLabel = "collation abort";
	RUN(db, "CREATE TABLE big(s TEXT)");
	RUN(db, "WITH RECURSIVE c(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM c WHERE i < 100000)"
	        " INSERT INTO big SELECT substr(hex(randomblob(8)), 1, 1 + abs(random()) % 16) FROM c");
	CHECK(createCollation(db, "ab", T_ABORT) == 0, "create ab");
	stmt2 = kitPrepare(db, "SELECT x FROM t ORDER BY x");
	memset(&k, 0, sizeof k);
	k.limits = limitsNew(0, 0, 0, 0);
	k.max = 1;
	rc = kitStep1(stmt2, &k, 0, NULL);
	CHECK(rc == 100 && k.header[0] == 1, "the second statement has started");
	stmt = kitPrepare(db, "SELECT count(*) FROM big WHERE s > 'M' COLLATE ab");
	abortAfter = 5;
	abortSeen = 0;
	memset(&k, 0, sizeof k);
	k.limits = limitsNew(0, 0, 0, 0);
	k.max = 1;
	rc = kitStep1(stmt, &k, 0, NULL);
	CHECK(rc == -2000 && k.closed, "the block's error closes the op: %lld", (long long)rc);
	CHECK(abortSeen == 5, "no comparison asked the image after the abort: %ld", abortSeen);
	CHECK(sl_test_interrupts() == interrupts0, "no sqlite3_interrupt outside the sorter");
	memset(&k, 0, sizeof k);
	k.limits = limitsNew(0, 0, 0, 0);
	k.max = 4;
	rc = kitStep1(stmt2, &k, 0, NULL);
	CHECK(rc == 101 && k.header[0] == 2, "the second statement runs on: %lld, %u rows", (long long)rc, k.header[0]);
	release(stmt);
	release(stmt2);
	/* in the sorter: sqlite3_interrupt (connection-wide) */
	stmt = kitPrepare(db, "SELECT s FROM big ORDER BY s COLLATE ab");
	abortSeen = 0;
	memset(&k, 0, sizeof k);
	k.limits = limitsNew(0, 0, 0, 0);
	k.max = 1;
	rc = kitStep1(stmt, &k, 0, NULL);
	CHECK(rc == -2000 && abortSeen == 5, "the sort's op closed");
	CHECK(sl_test_interrupts() == interrupts0 + 1, "the sorter's zeros: sqlite3_interrupt (%u)", sl_test_interrupts() - interrupts0);
	release(stmt);
	/* the same interrupt from an inner statement's sorter, inside a block of
	   an outer statement with an aggregate of the image: the outer
	   statement is interrupted too, and its group's final answers NULL
	   without asking the image (agy u6 A3: sqlite3_is_interrupted) */
	kitLabel = "interrupted outer aggregate";
	CHECK(createFunction(db, "sortit", 1, 0, SL_FUNC_SCALAR, T_SORTIT) == 0, "create sortit");
	sortStmt = kitPrepare(db, "SELECT s FROM big ORDER BY s COLLATE ab");
	stmt = kitPrepare(db, "SELECT mysum(sortit(x)) FROM g");
	{
		long finals = sumFinals, steps = sumSteps;

		rc = kitStepAll(stmt, 1, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
		CHECK(rc == 9 && n == 0 && sortitCalls >= 2 && sumSteps > steps && sumFinals == finals,
		      "the outer statement interrupted (%lld, %zu rows), its final not asked (%ld finals, %ld steps)", (long long)rc, n,
		      sumFinals - finals, sumSteps - steps);
		CHECK(sl_test_interrupts() == interrupts0 + 2, "the inner sorter's sqlite3_interrupt");
	}
	release(stmt);
	release(sortStmt);
	/* in a write: the transaction does not commit what zeros ordered */
	RUN(db, "CREATE TABLE w(s TEXT)");
	RUN(db, "CREATE INDEX wi ON w(s COLLATE ab)");
	stmt = kitPrepare(db, "INSERT INTO w SELECT s FROM big LIMIT 200");
	abortAfter = 3;
	abortSeen = 0;
	memset(&k, 0, sizeof k);
	k.limits = limitsNew(0, 0, 0, 0);
	k.max = 1;
	rc = kitStep1(stmt, &k, 0, NULL);
	CHECK(rc == -2000, "the insert's op closed");
	release(stmt);
	abortAfter = 1000000000;
	CHECK(intOf(value1(db, "SELECT count(*) FROM w", 0)) == 0, "nothing of the insert stayed");
	stmt = kitPrepare(db, "PRAGMA integrity_check");
	kitStepAll(stmt, 4, limitsNew(0, 0, 0, 0), &rows, &n, NULL);
	release(stmt);
	CHECK(n == 1 && isString(fake_slot(rows, 0), "ok"), "integrity_check");

	/* a prepare op of a String the glue converts: the copy is the op's */
	kitLabel = "prepare";
	info = words(8);
	rc = kitPrepareRc(db, wstr("SELECT x FROM t; SELECT 2"), info);
	CHECK(isHandle(rc) && W(info)[0] == 16, "a WideString's tail in characters: %u", W(info)[0]);
	if (isHandle(rc)) {
		release(rc);
	}

	CHECK(sl_test_live_ops() == 0, "no op left: %u", sl_test_live_ops());
	release(db);
	fake_set_kit_probe(NULL);
	printf("gluetest: %s: %ld requests answered, %ld made again on the VM's stack, %ld rows without room, %ld resumes\n",
	       section, kitRequests, kitUndelivered, kitNoRoom, kitResumes);
	kitLabel = "";
}


/*** G10 random ***/

static int64_t pool[12];
static long randomAnswers, randomHandles;

static void
refillPool(void)
{
	int64_t db = memory(), db2 = memory();

	run(db, "CREATE TABLE IF NOT EXISTS r(k INTEGER PRIMARY KEY, v)");
	run(db, "INSERT INTO r(v) VALUES ('a'), (x'01'), (2.5), (NULL)");
	pool[0] = db;
	pool[1] = db2;
	pool[2] = prepare(db, "SELECT * FROM r");
	pool[3] = prepare(db, "SELECT ?, ?");
	pool[4] = prepare(db, "INSERT INTO r(v) VALUES (?)");
	pool[5] = prepare(db2, "SELECT 1");
	{
		sqInt a[6];

		a[0] = I(db);
		a[1] = bstr("main");
		a[2] = bstr("r");
		a[3] = bstr("v");
		a[4] = I(2);
		a[5] = fakeFalseObject;
		pool[6] = intAnswer(pBlobOpen, 6, a);
		a[1] = bstr("main");
		pool[7] = intAnswer(pSessionCreate, 2, a);
		a[0] = I(db2);
		a[1] = bstr("main");
		a[2] = I(db);
		a[3] = bstr("main");
		pool[8] = intAnswer(pBackupInit, 4, a);
	}
	pool[9] = pool[2] + 1;
	pool[10] = ((int64_t)1 << 56) | 5;
	pool[11] = pool[0] ^ ((int64_t)1 << 41);
}

static sqInt
randomObject(void)
{
	switch (below(24)) {
	case 0: return I((sqInt)below(10) - 2);
	case 1: case 2: case 3: return I(pool[below(12)]);
	case 4: return bstr(below(2) ? "SELECT 1" : "main");
	case 5: return wstr("r");
	case 6: return barray("\xc3\xa9", 2);
	case 7: return words(below(12));
	case 8: return array(below(9));
	case 9: return fakeNil;
	case 10: return fakeTrueObject;
	case 11: return fakeFalseObject;
	case 12: return limitsNew(below(2) ? 0xFFFFFFFFu : 0, below(3) * 5, below(4), 0);
	case 13: return I((sqInt)(next() >> 4));
	case 14: return fake_character(below(300));
	case 15: return fake_forwarder();
	case 16: return fake_compiled_method(8);
	case 17: return fake_boxed_float(1.5);
	case 18: return wideProto();
	case 19: return fake_new(fakeByteArray, below(8));
	case 20: return fake_large((const uint8_t *)"\1\2\3\4\5\6\7\x08\x09", below(10), below(2));
	case 21: return fake_bytes(fakeByteString, ":memory:", 8);
	case 22: { sqInt e[2]; e[0] = barray("x", 1); e[1] = I(1); return fake_array(fakeArray, e, below(3)); }
	default: return fake_new(fakeFraction, 0);
	}
}

static sqInt
randomValue(void)
{
	switch (below(9)) {
	case 0: return fakeNil;
	case 1: return I((sqInt)below(1000) - 500);
	case 2: return fake_boxed_float(below(2) ? 1.25 : NAN);
	case 3: return bstr("\xe9t\xe9");
	case 4: { uint32_t w[2] = { 0x4E2D, below(2) ? 0xD800 : 'x' }; return wstrU(w, 2); }
	case 5: return barray("\x01\xc3", below(3));
	case 6: return fake_large((const uint8_t *)"\xff\xff\xff\xff\xff\xff\xff\xff\x01", 8 + below(2), below(2));
	case 7: return below(2) ? fakeTrueObject : fakeFalseObject;
	default: return randomObject();
	}
}

/* Well-formed arguments for the primitive at table index k (then one of
   them may be replaced by a random object) */
static void
validArgs(Primitive p, sqInt *a)
{
	int64_t db0 = pool[0], db1 = pool[1];

	if (p == pBackupInit) { a[0] = I(db1); a[1] = bstr("main"); a[2] = I(db0); a[3] = bstr("main"); }
	else if (p == pBackupStep) { a[0] = I(pool[8]); a[1] = I(1 + below(4)); a[2] = words(4); }
	else if (p == pBind) { sqInt v[2]; v[0] = randomValue(); v[1] = randomValue();
		a[0] = I(pool[3]); a[1] = fake_array(fakeArray, v, 2); a[2] = below(2) ? fakeNil : barray("\0\x01", 2);
		a[3] = words(2); }
	else if (p == pBlobInfo) { a[0] = I(pool[6]); a[1] = below(2) ? fakeNil : I(below(4)); }
	else if (p == pBlobOpen) { a[0] = I(db0); a[1] = bstr("main"); a[2] = bstr("r"); a[3] = bstr("v");
		a[4] = I(below(5)); a[5] = below(2) ? fakeTrueObject : fakeFalseObject; }
	else if (p == pBlobRead || p == pBlobWrite) { a[0] = I(pool[6]); a[1] = I(below(3)); a[2] = fake_new(fakeByteArray, 4);
		a[3] = I(below(3)); a[4] = I(below(3)); }
	else if (p == pChangesetApply) { a[0] = I(db1); a[1] = barray("T\x02\x01r\0\x12\x01\x01\0\0\0\0\0\0\0\x09\x05", 17);
		a[2] = below(2) ? fakeNil : array2(bstr("r"), wstr("q")); a[3] = barray("\0\x01\0\x02\0\0", 6); a[4] = I(below(16));
		a[5] = limitsNew(0, below(20), 0, 0); a[6] = array(below(3)); a[7] = words(6); }
	else if (p == pChangesetCombine) { a[0] = array2(barray("T", below(2)), barray("", 0)); a[1] = fakeFalseObject; }
	else if (p == pChangesetDecode) { a[0] = barray("T\x02\x01r\0\x12\x01\x01\0\0\0\0\0\0\0\x09\x05", below(18));
		a[1] = wideProto(); }
	else if (p == pChangesetInvert) { a[0] = barray("T\x02\x01r\0\x12\x01\x01\0\0\0\0\0\0\0\x09\x05", below(18)); }
	else if (p == pConnectionInfo || p == pLastError) { a[0] = I(below(2) ? db0 : db1); }
	else if (p == pDbConfig) { a[0] = I(db0); a[1] = I(below(9)); a[2] = I(-1); }
	else if (p == pDeserialize) { a[0] = I(db1); a[1] = bstr(below(2) ? "main" : "temp"); a[2] = barray("SQLite format 3", 15);
		a[3] = fakeTrueObject; }
	else if (p == pErrorString) { a[0] = I((sqInt)below(4000) - 100); }
	else if (p == pOpen) { a[0] = bstr(":memory:"); a[1] = I(2); a[2] = below(2) ? fakeNil : bstr("memdb"); }
	else if (p == pPrepare) { a[0] = I(db0); a[1] = below(2) ? bstr("SELECT * FROM r; SELECT 2") : wstr("SELECT k FROM r");
		a[2] = I(0); a[3] = I(below(8)); a[4] = I(below(10)); a[5] = words(8); }
	else if (p == pRelease) { a[0] = I(pool[2 + below(7)]); }
	else if (p == pReset) { a[0] = I(pool[2 + below(4)]); a[1] = below(2) ? fakeTrueObject : fakeFalseObject; }
	else if (p == pSerialize) { a[0] = I(db0); a[1] = bstr(below(2) ? "main" : "nosuch"); }
	else if (p == pSessionAttach) { a[0] = I(pool[7]); a[1] = below(2) ? fakeNil : bstr("r"); }
	else if (p == pSessionChangeset) { a[0] = I(pool[7]); a[1] = below(2) ? fakeTrueObject : fakeFalseObject; }
	else if (p == pSessionConfig) { a[0] = I(pool[7]); a[1] = I((sqInt)below(3) - 1); a[2] = I((sqInt)below(3) - 1); }
	else if (p == pSessionCreate) { a[0] = I(db0); a[1] = bstr("main"); }
	else if (p == pSetLimit) { a[0] = I(db0); a[1] = I(below(14)); a[2] = I(-1); }
	else if (p == pStatementInfo) { a[0] = I(pool[2 + below(4)]); }
	else if (p == pStep) { int max = 1 + (int)below(4); a[0] = I(pool[2]); a[1] = array((size_t)(2 * max)); a[2] = I(max);
		a[3] = limitsNew(below(2) ? 0xFFFFFFFFu : 0, below(20), below(3), 0); a[4] = words(10); a[5] = wideProto(); }
	else if (p == pUtf8Count) { a[0] = barray("a\xc3\xa9", 3); a[1] = I(below(3)); a[2] = I(below(4)); }
	else if (p == pUtf8Encode) { a[0] = below(2) ? bstr("a\xe9") : wstr("abc"); }
	else if (p == pCreateFunction) { a[0] = I(db0); a[1] = bstr(below(2) ? "f" : "g"); a[2] = I((sqInt)below(4) - 1);
		a[3] = I(below(4)); a[4] = I(below(3)); a[5] = I(below(3)); }
	else if (p == pCreateCollation) { a[0] = I(db0); a[1] = bstr("c"); a[2] = I(below(3)); }
	else if (p == pSetAuthorizer) { a[0] = I(db0); a[1] = I(0); }     /* (a block would deny every prepare without an op) */
	else if (p == pSetProgress) { a[0] = I(db0); a[1] = I(below(3)); a[2] = I(below(3)); }
	else if (p == pCallbackClose) { a[0] = below(2) ? fake_new(opClass, 0) : array(11); }
	else if (p == pCallbackResume) { a[0] = below(2) ? fake_new(opClass, 0) : array(11); a[1] = I(below(3));
		/* (nil: no id; else the id of no live op, of an earlier nonce) */
		if (below(2)) { fake_set_slot(a[0], 0, I(((sqInt)1 << 56) | (sqInt)below(1000))); } }
	else if (p == pInfo || p == pStatistics || p == pCallbackInfo) { }
}

static void
checkRandom(long rounds)
{
	long r;
	int k;

	section = "G10 random";
	refillPool();
	for (r = 0; r < rounds; r++) {
		size_t mark = fake_mark();
		int i, n;
		sqInt a[9];
		FakeAnswer f;
		Primitive p;

		do {
			k = (int)below(NPRIMS);
			p = *table[k].p;
		} while (p == pReleaseAll || p == pSetHeapLimit);
		n = table[k].nargs;
		validArgs(p, a);
		for (i = 0; i < n; i++) {
			if (below(3) == 0 && below((uint32_t)n) == 0) {
				a[i] = randomObject();
			}
			if (below(6) == 0 && fake_is_object(a[i]) && a[i] != fakeNil && a[i] != fakeTrueObject
			    && a[i] != fakeFalseObject) {
				fake_set_immutable(a[i], 1);
			}
		}
		fake_allow_store(p == pStep ? a[1] : p == pChangesetApply ? a[6] : 0);
		f = fake_call(p, fakeNil, n, a);
		fake_allow_store(0);
		CHECK(f.protocolErrors == 0, "%s: protocol error: %s", table[k].name, fake_last_error());
		CHECK(f.returned || f.code == PrimErrBadArgument || f.code == PrimErrBadIndex || f.code == PrimErrNotFound
		      || f.code == PrimErrNoModification, "%s: failure %lld", table[k].name, (long long)f.code);
		randomAnswers += f.returned;
		if (f.returned && fake_is_int(f.value) && isHandle(fake_int_value(f.value))) {
			randomHandles++;
			release(fake_int_value(f.value));
		}
		fake_release(mark);
		if (r % 2000 == 1999) {
			for (i = 0; i < 9; i++) {
				release(pool[i]);
			}
			refillPool();
		}
	}
	for (k = 0; k < 9; k++) {
		release(pool[k]);
	}
	CHECK(rounds < 1000 || randomAnswers > rounds / 50, "only %ld of %ld random calls answered", randomAnswers, rounds);
}


int
main(int argc, char **argv)
{
	struct VirtualMachine *vm = fake_init();
	long rounds = argc > 1 ? atol(argv[1]) : 20000;

	if (argc > 2) {
		dir = argv[2];
		if (chdir(dir) != 0) {
			printf("gluetest: cannot enter %s\n", dir);
			return 1;
		}
		dir = ".";
	}
	checkModule(vm);
	checkInfo();
	checkArity();
	checkConnections();
	checkPrepare();
	checkValues();
	checkBind();
	checkPending();
	checkStep();
	checkBackupBlob();
	checkSessions();
	checkText();
	checkAliasing();
	checkCallbacks();
	kitResume = 1;
	checkCallbacks();
	kitResume = 0;
	checkRandom(rounds);
	section = "G1 module";
	call(pReleaseAll, 0, NULL);
	CHECK(shutdown() == 1, "shutdownModule");
#ifdef SL_TESTING
	CHECK(sl_test_reentrancy_check() == 0, "nested engine calls");
#endif
	fake_free_all();
	printf("gluetest: random calls: %ld answered (%ld handles made), the others failed as the contract says\n",
	       randomAnswers, randomHandles);
	printf("gluetest: %ld checks, %ld failures\n", checks, failures);
	return failures ? 1 : 0;
}
