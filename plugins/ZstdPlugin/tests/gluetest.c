/* gluetest.c -- the tests of the ZstdPlugin's glue (src/common/ZstdPlugin.c)
 * on the fake VM of fakevm.c, with the engine, the asynchronous jobs of the
 * VM core (their pool runs the jobs: the test waits as the image does) and
 * zstd; run by tests/run-c-tests.sh (lane glue), as a shared plugin and as a
 * builtin one (-DSQUEAK_BUILTIN_PLUGIN -DGLUE_BUILTIN: the functions are
 * found in ZstdPlugin_exports, as the Emscripten VM finds them).
 *
 *   G1 module      setInterpreter, the name, initialiseModule, the table
 *   G2 info        the Array of primitiveInfo
 *   G3 arguments   every primitive with a wrong argument count, and each
 *                  argument of the wrong class (a ByteSymbol, a WordArray, an
 *                  Array, nil, a SmallInteger), out of range, or a read-only
 *                  destination: the failure code, and nothing allocated,
 *                  stored or written
 *   G4 sync        primitiveCompress, primitiveDecompress and
 *                  primitiveContentSize on a ByteArray and a ByteString, at
 *                  an offset; a small destination answers a negative code
 *   G5 streams     a compressor and a decompressor through the primitives,
 *                  three jobs each (waited for through the core), takes into
 *                  a destination at an index; stale handles; error names
 *   G6 shutdown    shutdownModule while a job runs; the handles stale after,
 *                  also after initialiseModule again (a new stream in the same
 *                  slot gets another handle)
 *
 * Prints "gluetest: N checks, M failures"; exits 1 on a failure.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fakevm.h"
#include "pharovm/asyncJobs.h"
#include "zsEngine.h"	/* zs_testing_set_budget (ZS_TESTING) */

typedef sqInt (*Primitive)(void);

#ifdef GLUE_BUILTIN
extern void *ZstdPlugin_exports[][3];
#else
extern const char *getModuleName(void);
extern sqInt initialiseModule(void);
extern sqInt shutdownModule(void);
extern sqInt setInterpreter(struct VirtualMachine *);
extern sqInt primitiveCompress(void), primitiveCompressBound(void), primitiveCompressorNew(void), primitiveContentSize(void),
	primitiveDecompress(void), primitiveDecompressorNew(void), primitiveErrorName(void), primitiveInfo(void),
	primitiveStreamFree(void), primitiveStreamOutputSize(void), primitiveStreamSubmit(void), primitiveStreamTake(void);
#endif

intptr_t signalSemaphoreWithIndex(intptr_t index);
intptr_t
signalSemaphoreWithIndex(intptr_t index)
{
	(void)index;
	return 1;
}

static long checks, failures;
static const char *section = "";

static void
failed(const char *format, ...)
{
	va_list args;

	if (++failures <= 60) {
		va_start(args, format);
		printf("%s FAILED: ", section);
		vprintf(format, args);
		printf("\n");
		va_end(args);
	}
}

#define CHECK(cond, ...) do { checks++; if (!(cond)) failed(__VA_ARGS__); } while (0)

static Primitive pInfo, pBound, pCompress, pDecompress, pContentSize, pCompressorNew, pDecompressorNew, pSubmit,
	pOutputSize, pTake, pFree, pErrorName;
static sqInt (*shutdown)(void);
static sqInt (*reinit)(void);

#ifdef GLUE_BUILTIN
static void *
entry(const char *name)
{
	for (int i = 0; ZstdPlugin_exports[i][1]; i++)
		if (strcmp(ZstdPlugin_exports[i][1], name) == 0)
			return ZstdPlugin_exports[i][2];
	return NULL;
}
#endif


/*** Calls ***/

static FakeAnswer
call(Primitive p, int nargs, const sqInt *args)
{
	FakeAnswer a = fake_call(p, fakeNil, nargs, args);

	CHECK(a.protocolErrors == 0, "protocol error: %s", fake_last_error());
	return a;
}

static sqInt
answerOf(Primitive p, int nargs, const sqInt *args)
{
	FakeAnswer a = call(p, nargs, args);

	CHECK(a.code == 0 && a.returned, "the call failed with %lld", (long long)a.code);
	return a.returned ? a.value : fakeNil;
}

static sqInt
intAnswer(Primitive p, int nargs, const sqInt *args)
{
	sqInt v = answerOf(p, nargs, args);

	CHECK(fake_is_int(v), "the answer is not a SmallInteger");
	return fake_is_int(v) ? fake_int_value(v) : -999999;
}

/* A failing call: it must answer, allocate and store nothing, and change
 * no byte of a bytes argument; answers the failure code */
static sqInt
failureOf(Primitive p, int nargs, const sqInt *args)
{
	unsigned char *copies[8] = { 0 };
	FakeAnswer a;

	for (int i = 0; i < nargs && i < 8; i++)
		if (!fake_is_int(args[i]) && fake_is_object(args[i]) && fake_format(args[i]) >= 16) {
			copies[i] = malloc(fake_body_bytes(args[i]) + 1);
			memcpy(copies[i], fake_body(args[i]), fake_body_bytes(args[i]));
		}
	a = call(p, nargs, args);
	CHECK(a.code != 0 && !a.returned && a.allocations == 0 && a.stores == 0, "expected a failure: code %lld returned %d",
		(long long)a.code, a.returned);
	for (int i = 0; i < nargs && i < 8; i++)
		if (copies[i]) {
			CHECK(memcmp(copies[i], fake_body(args[i]), fake_body_bytes(args[i])) == 0, "argument %d changed", i);
			free(copies[i]);
		}
	return a.code;
}

static sqInt
I(sqInt v)
{
	return fake_int(v);
}

static sqInt
bytes(sqInt cls, const void *p, size_t n)
{
	return fake_bytes(cls, p, n);
}

static unsigned char *
body(sqInt oop)
{
	return fake_body(oop);
}

/* Waits until the job ended; answers its state (the record drained) */
static int
waitJob(sqInt id, int64_t *value)
{
	int state;
	int64_t records[3 * 16];
	struct timespec ms = { 0, 1000000 };

	while ((state = async_state(id, value, NULL)) >= 0 && state < ASYNC_DONE)
		nanosleep(&ms, NULL);
	async_discard(id);
	while (async_next_finished(records, 16) > 0)
		;
	return state;
}


/*** Sections ***/

static void
checkModule(struct VirtualMachine *vm)
{
	const char *(*name)(void);
	sqInt (*init)(void), (*setInterp)(struct VirtualMachine *);

	section = "G1 module";
#ifdef GLUE_BUILTIN
	{
		int rows;

		for (rows = 0; ZstdPlugin_exports[rows][1]; rows++)
			CHECK(strcmp(ZstdPlugin_exports[rows][0], "ZstdPlugin") == 0, "row %d", rows);
		CHECK(rows == 16, "%d rows in ZstdPlugin_exports, not 16", rows);
	}
	name = (const char *(*)(void))entry("getModuleName");
	init = (sqInt (*)(void))entry("initialiseModule");
	setInterp = (sqInt (*)(struct VirtualMachine *))entry("setInterpreter");
	shutdown = (sqInt (*)(void))entry("shutdownModule");
	pInfo = (Primitive)entry("primitiveInfo");
	pBound = (Primitive)entry("primitiveCompressBound");
	pCompress = (Primitive)entry("primitiveCompress");
	pDecompress = (Primitive)entry("primitiveDecompress");
	pContentSize = (Primitive)entry("primitiveContentSize");
	pCompressorNew = (Primitive)entry("primitiveCompressorNew");
	pDecompressorNew = (Primitive)entry("primitiveDecompressorNew");
	pSubmit = (Primitive)entry("primitiveStreamSubmit");
	pOutputSize = (Primitive)entry("primitiveStreamOutputSize");
	pTake = (Primitive)entry("primitiveStreamTake");
	pFree = (Primitive)entry("primitiveStreamFree");
	pErrorName = (Primitive)entry("primitiveErrorName");
	if (!(name && init && setInterp && shutdown && pInfo && pBound && pCompress && pDecompress && pContentSize
	      && pCompressorNew && pDecompressorNew && pSubmit && pOutputSize && pTake && pFree && pErrorName)) {
		printf("gluetest: a function is missing from the table\n");
		exit(1);
	}
	CHECK(strcmp(name(), "ZstdPlugin (i)") == 0, "module name %s", name());
#else
	name = getModuleName;
	init = initialiseModule;
	setInterp = setInterpreter;
	shutdown = shutdownModule;
	pInfo = primitiveInfo;
	pBound = primitiveCompressBound;
	pCompress = primitiveCompress;
	pDecompress = primitiveDecompress;
	pContentSize = primitiveContentSize;
	pCompressorNew = primitiveCompressorNew;
	pDecompressorNew = primitiveDecompressorNew;
	pSubmit = primitiveStreamSubmit;
	pOutputSize = primitiveStreamOutputSize;
	pTake = primitiveStreamTake;
	pFree = primitiveStreamFree;
	pErrorName = primitiveErrorName;
	CHECK(strcmp(name(), "ZstdPlugin (e)") == 0, "module name %s", name());
#endif
	CHECK(setInterp(vm) == 1, "setInterpreter");
	CHECK(init() == 1, "initialiseModule");
	reinit = init;
}

static void
checkInfo(void)
{
	sqInt info, version;

	section = "G2 info";
	info = answerOf(pInfo, 0, NULL);
	CHECK(fake_class_of(info) == fakeArray && fake_size(info) == 12, "an Array of 12");
	version = fake_slot(info, 1);
	CHECK(fake_class_of(version) == fakeByteString && fake_size(version) == 14
	      && memcmp(body(version), "ZstdPlugin 1.0", 14) == 0, "version");
	CHECK(fake_int_value(fake_slot(info, 0)) == 1 && fake_int_value(fake_slot(info, 2)) == 10600
	      && fake_int_value(fake_slot(info, 4)) == 22 && fake_int_value(fake_slot(info, 5)) == 3
	      && fake_int_value(fake_slot(info, 10)) == 256 * 1024, "values");
	failureOf(pInfo, 1, (sqInt[]){ I(1) });
}

static void
checkArguments(void)
{
	unsigned char text[300];
	sqInt src, dst, ro, sym, words, arr, str, big, h;

	section = "G3 arguments";
	for (int i = 0; i < 300; i++)
		text[i] = (unsigned char)("abcabd"[i % 6]);
	src = bytes(fakeByteArray, text, 300);
	str = bytes(fakeByteString, text, 300);
	dst = fake_new(fakeByteArray, 1000);
	ro = fake_new(fakeByteArray, 1000);
	fake_set_immutable(ro, 1);
	sym = bytes(fakeByteSymbol, text, 300);
	words = fake_new(fakeWordArray, 75);
	arr = fake_new(fakeArray, 3);
	big = fake_new(fakeByteArray, 256 * 1024 + 1);
	/* counts */
	CHECK(failureOf(pBound, 0, NULL) == PrimErrBadNumArgs, "bound count");
	CHECK(failureOf(pCompress, 4, (sqInt[]){ src, I(1), I(300), I(3) }) == PrimErrBadNumArgs, "compress count");
	CHECK(failureOf(pSubmit, 5, (sqInt[]){ I(1), src, I(1), I(3), fakeTrueObject }) == PrimErrBadNumArgs, "submit count");
	CHECK(failureOf(pTake, 2, (sqInt[]){ I(1), dst }) == PrimErrBadNumArgs, "take count 2");
	CHECK(failureOf(pTake, 5, (sqInt[]){ I(1), dst, I(1), I(1), I(1) }) == PrimErrBadNumArgs, "take count 5");
	/* bound */
	CHECK(failureOf(pBound, 1, (sqInt[]){ I(-1) }) == PrimErrBadArgument, "bound -1");
	CHECK(failureOf(pBound, 1, (sqInt[]){ fakeNil }) == PrimErrBadArgument, "bound nil");
	CHECK(intAnswer(pBound, 1, (sqInt[]){ I(1000) }) > 1000, "bound 1000");
	/* sources */
	for (int k = 0; k < 4; k++) {
		sqInt bad = k == 0 ? sym : k == 1 ? words : k == 2 ? arr : I(7);

		CHECK(failureOf(pCompress, 5, (sqInt[]){ bad, I(1), I(10), I(3), dst }) == PrimErrBadArgument, "compress source %d", k);
		CHECK(failureOf(pDecompress, 4, (sqInt[]){ bad, I(1), I(10), dst }) == PrimErrBadArgument, "decompress source %d", k);
		CHECK(failureOf(pContentSize, 3, (sqInt[]){ bad, I(1), I(10) }) == PrimErrBadArgument, "content size source %d", k);
	}
	/* ranges */
	CHECK(failureOf(pCompress, 5, (sqInt[]){ src, I(0), I(10), I(3), dst }) == PrimErrBadArgument, "from 0");
	CHECK(failureOf(pCompress, 5, (sqInt[]){ src, I(1), I(301), I(3), dst }) == PrimErrBadArgument, "to past the end");
	CHECK(failureOf(pCompress, 5, (sqInt[]){ src, I(5), I(3), I(3), dst }) == PrimErrBadArgument, "to < from - 1");
	CHECK(failureOf(pCompress, 5, (sqInt[]){ big, I(1), I(256 * 1024 + 1), I(3), dst }) == PrimErrBadArgument, "above 256 KiB");
	CHECK(failureOf(pDecompress, 4, (sqInt[]){ big, I(1), I(256 * 1024 + 1), dst }) == PrimErrBadArgument, "decompress above 256 KiB");
	CHECK(failureOf(pCompress, 5, (sqInt[]){ src, I(1), I(10), I(23), dst }) == PrimErrBadArgument, "level 23");
	CHECK(failureOf(pCompress, 5, (sqInt[]){ src, I(1), I(10), fakeNil, dst }) == PrimErrBadArgument, "level nil");
	/* destinations: a ByteArray exactly, writable */
	CHECK(failureOf(pCompress, 5, (sqInt[]){ src, I(1), I(10), I(3), str }) == PrimErrBadArgument, "a ByteString destination");
	CHECK(failureOf(pCompress, 5, (sqInt[]){ src, I(1), I(10), I(3), sym }) == PrimErrBadArgument, "a ByteSymbol destination");
	CHECK(failureOf(pCompress, 5, (sqInt[]){ src, I(1), I(10), I(3), words }) == PrimErrBadArgument, "a WordArray destination");
	CHECK(failureOf(pCompress, 5, (sqInt[]){ src, I(1), I(10), I(3), ro }) == PrimErrNoModification, "read-only destination");
	CHECK(failureOf(pDecompress, 4, (sqInt[]){ src, I(1), I(10), ro }) == PrimErrNoModification, "read-only destination");
	/* streams */
	CHECK(failureOf(pCompressorNew, 4, (sqInt[]){ I(23), I(0), fakeTrueObject, I(-1) }) == PrimErrBadArgument, "level");
	CHECK(failureOf(pCompressorNew, 4, (sqInt[]){ I(3), I(-1), fakeTrueObject, I(-1) }) == PrimErrBadArgument, "workers -1");
	CHECK(failureOf(pCompressorNew, 4, (sqInt[]){ I(3), I(65), fakeTrueObject, I(-1) }) == PrimErrBadArgument, "workers 65");
	CHECK(failureOf(pCompressorNew, 4, (sqInt[]){ I(3), I(0), fakeNil, I(-1) }) == PrimErrBadArgument, "checksum nil");
	CHECK(failureOf(pCompressorNew, 4, (sqInt[]){ I(3), I(0), fakeTrueObject, I(-2) }) == PrimErrBadArgument, "pledged -2");
	CHECK(failureOf(pDecompressorNew, 2, (sqInt[]){ I(-1), I(0) }) == PrimErrBadArgument, "cap -1");
	CHECK(failureOf(pDecompressorNew, 2, (sqInt[]){ I(10), I(9) }) == PrimErrBadArgument, "window 9");
	CHECK(failureOf(pDecompressorNew, 2, (sqInt[]){ I(10), I(28) }) == PrimErrBadArgument, "window 28");
	h = intAnswer(pCompressorNew, 4, (sqInt[]){ I(3), I(0), fakeFalseObject, I(-1) });
	CHECK(failureOf(pSubmit, 6, (sqInt[]){ I(h), sym, I(1), I(3), fakeTrueObject, I(1) }) == PrimErrBadArgument, "submit a Symbol");
	CHECK(failureOf(pSubmit, 6, (sqInt[]){ I(h), src, I(1), I(3), fakeNil, I(1) }) == PrimErrBadArgument, "submit end nil");
	CHECK(failureOf(pSubmit, 6, (sqInt[]){ I(h), src, I(1), I(3), fakeTrueObject, fakeNil }) == PrimErrBadArgument, "submit key nil");
	CHECK(failureOf(pSubmit, 6, (sqInt[]){ I(h + 1), src, I(1), I(3), fakeTrueObject, I(1) }) == PrimErrNotFound, "submit stale");
	CHECK(failureOf(pTake, 3, (sqInt[]){ I(h), dst, I(0) }) == PrimErrBadArgument, "take at 0");
	CHECK(failureOf(pTake, 3, (sqInt[]){ I(h), dst, I(1002) }) == PrimErrBadArgument, "take past the end");
	CHECK(failureOf(pTake, 3, (sqInt[]){ I(h), ro, I(1) }) == PrimErrNoModification, "take into a read-only");
	CHECK(failureOf(pTake, 3, (sqInt[]){ I(h), str, I(1) }) == PrimErrBadArgument, "take into a ByteString");
	CHECK(intAnswer(pTake, 3, (sqInt[]){ I(h), dst, I(1001) }) == 0, "take at size + 1");
	CHECK(failureOf(pTake, 4, (sqInt[]){ I(h), dst, I(1), I(-1) }) == PrimErrBadArgument, "take count -1");
	CHECK(failureOf(pTake, 4, (sqInt[]){ I(h), dst, I(1), fakeNil }) == PrimErrBadArgument, "take count nil");
	CHECK(failureOf(pTake, 4, (sqInt[]){ I(h), dst, I(0), I(5) }) == PrimErrBadArgument, "take at 0 with a count");
	CHECK(intAnswer(pTake, 4, (sqInt[]){ I(h), dst, I(1), I(5) }) == 0, "take with a count, nothing made");
	CHECK(failureOf(pOutputSize, 1, (sqInt[]){ fakeNil }) == PrimErrBadArgument, "output size nil");
	CHECK(failureOf(pFree, 1, (sqInt[]){ I(12345) }) == PrimErrNotFound, "free 12345");
	CHECK(answerOf(pFree, 1, (sqInt[]){ I(h) }) == fakeTrueObject, "free");
	CHECK(failureOf(pFree, 1, (sqInt[]){ I(h) }) == PrimErrNotFound, "free twice");
	CHECK(failureOf(pErrorName, 1, (sqInt[]){ fakeNil }) == PrimErrBadArgument, "error name nil");
}

static void
checkSync(void)
{
	size_t n = 100000;
	unsigned char *text = malloc(n);
	sqInt src, str, z, back, small;
	sqInt m, k;

	section = "G4 sync";
	for (size_t i = 0; i < n; i++)
		text[i] = (unsigned char)("the cat sat on the mat\n"[(i * 7 + i / 13) % 23]);
	src = bytes(fakeByteArray, text, n);
	str = bytes(fakeByteString, text, n);
	z = fake_new(fakeByteArray, (size_t)intAnswer(pBound, 1, (sqInt[]){ I((sqInt)n) }) + 7);
	m = intAnswer(pCompress, 5, (sqInt[]){ src, I(1), I((sqInt)n), I(3), z });
	CHECK(m > 0 && m < (sqInt)n, "compressed %lld", (long long)m);
	CHECK(intAnswer(pContentSize, 3, (sqInt[]){ z, I(1), I(m) }) == (sqInt)n, "content size");
	back = fake_new(fakeByteArray, n);
	CHECK(intAnswer(pDecompress, 4, (sqInt[]){ z, I(1), I(m), back }) == (sqInt)n && memcmp(body(back), text, n) == 0, "round trip");
	small = fake_new(fakeByteArray, n - 1);
	CHECK(intAnswer(pDecompress, 4, (sqInt[]){ z, I(1), I(m), small }) == -2001, "a small destination: -2001");
	/* a ByteString at an offset */
	k = intAnswer(pCompress, 5, (sqInt[]){ str, I(1001), I(2000), I(1), z });
	CHECK(k > 0, "ByteString");
	CHECK(intAnswer(pDecompress, 4, (sqInt[]){ z, I(1), I(k), back }) == 1000 && memcmp(body(back), text + 1000, 1000) == 0,
	      "ByteString round trip");
	CHECK(intAnswer(pCompress, 5, (sqInt[]){ src, I(1), I((sqInt)n), I(3), small = fake_new(fakeByteArray, 10) }) < -1000,
	      "a destination too small to compress into: a zstd code");
	CHECK(intAnswer(pDecompress, 4, (sqInt[]){ src, I(1), I(100), back }) < -1000, "not a frame");
	CHECK(intAnswer(pCompress, 5, (sqInt[]){ src, I(1), I(0), I(3), z }) > 0, "an empty range");
	free(text);
}

static void
checkStreams(void)
{
	size_t n = 3 << 20;
	unsigned char *data = malloc(n);
	sqInt src, h, d, ids[3], out, back, name;
	int64_t value;
	sqInt size, zsize;

	section = "G5 streams";
	for (size_t i = 0; i < n; i++)
		data[i] = (unsigned char)("Pharo zstd stream\n"[(i * 31 + i / 777) % 18]);
	src = bytes(fakeByteArray, data, n);
	h = intAnswer(pCompressorNew, 4, (sqInt[]){ I(3), I(0), fakeTrueObject, I((sqInt)n) });
	for (int i = 0; i < 3; i++)
		ids[i] = intAnswer(pSubmit, 6, (sqInt[]){ I(h), src, I((sqInt)i * (1 << 20) + 1), I((sqInt)(i + 1) * (1 << 20)),
			i == 2 ? fakeTrueObject : fakeFalseObject, I(10 + i) });
	for (int i = 0; i < 3; i++)
		CHECK(waitJob(ids[i], &value) == ASYNC_DONE, "compress job %d", i);
	CHECK(failureOf(pSubmit, 6, (sqInt[]){ I(h), src, I(1), I(3), fakeTrueObject, I(1) }) == PrimErrInappropriate, "after the end");
	zsize = intAnswer(pOutputSize, 1, (sqInt[]){ I(h) });
	CHECK(zsize > 0 && zsize == value, "output size %lld, job value %lld", (long long)zsize, (long long)value);
	out = fake_new(fakeByteArray, (size_t)zsize + 10);
	/* bounded takes: 0, then 7 bytes, then the rest */
	CHECK(intAnswer(pTake, 4, (sqInt[]){ I(h), out, I(11), I(0) }) == 0, "take a count of 0");
	CHECK(intAnswer(pTake, 4, (sqInt[]){ I(h), out, I(11), I(7) }) == 7, "take a count of 7");
	CHECK(intAnswer(pOutputSize, 1, (sqInt[]){ I(h) }) == zsize - 7, "7 taken");
	CHECK(intAnswer(pTake, 4, (sqInt[]){ I(h), out, I(18), I(zsize + 100) }) == zsize - 7, "take the rest, a count above the room");
	CHECK(intAnswer(pOutputSize, 1, (sqInt[]){ I(h) }) == 0, "nothing left");
	CHECK(answerOf(pFree, 1, (sqInt[]){ I(h) }) == fakeTrueObject, "free");
	d = intAnswer(pDecompressorNew, 2, (sqInt[]){ I((sqInt)n), I(0) });
	ids[0] = intAnswer(pSubmit, 6, (sqInt[]){ I(d), out, I(11), I(10 + zsize / 2), fakeFalseObject, I(20) });
	ids[1] = intAnswer(pSubmit, 6, (sqInt[]){ I(d), out, I(11 + zsize / 2), I(10 + zsize), fakeTrueObject, I(21) });
	CHECK(waitJob(ids[0], &value) == ASYNC_DONE && waitJob(ids[1], &value) == ASYNC_DONE && value == (int64_t)n, "decompress jobs");
	back = fake_new(fakeByteArray, n);
	size = 0;
	while (size < (sqInt)n) {
		/* bounded pieces of 100,000 bytes straight into the answer */
		sqInt k = intAnswer(pTake, 4, (sqInt[]){ I(d), back, I(size + 1), I(100000) });

		CHECK(k <= 100000, "a bounded take answered %lld", (long long)k);

		if (k <= 0)
			break;
		size += k;
	}
	CHECK(size == (sqInt)n && memcmp(body(back), data, n) == 0, "streamed round trip");
	CHECK(answerOf(pFree, 1, (sqInt[]){ I(d) }) == fakeTrueObject, "free");
	/* a cap one byte short: the job fails with -2001 */
	d = intAnswer(pDecompressorNew, 2, (sqInt[]){ I((sqInt)n - 1), I(0) });
	ids[0] = intAnswer(pSubmit, 6, (sqInt[]){ I(d), out, I(11), I(10 + zsize), fakeTrueObject, I(30) });
	CHECK(waitJob(ids[0], &value) == ASYNC_FAILED && value == -2001, "cap: %lld", (long long)value);
	CHECK(failureOf(pSubmit, 6, (sqInt[]){ I(d), out, I(11), I(12), fakeTrueObject, I(31) }) == PrimErrInappropriate, "broken");
	answerOf(pFree, 1, (sqInt[]){ I(d) });
	/* a submit past the held memory's budget: PrimErrNoCMemory (a ZstdError in
	   the image), not PrimErrLimitExceeded (the jobs' limit, AsyncJobsLimit) */
	zs_testing_set_budget(1000);
	d = intAnswer(pDecompressorNew, 2, (sqInt[]){ I((sqInt)n), I(0) });
	CHECK(failureOf(pSubmit, 6, (sqInt[]){ I(d), out, I(11), I(10 + zsize), fakeTrueObject, I(32) }) == PrimErrNoCMemory,
		"a submit past the budget");
	answerOf(pFree, 1, (sqInt[]){ I(d) });
	zs_testing_set_budget(ZS_BUDGET);
	name = answerOf(pErrorName, 1, (sqInt[]){ I(-2001) });
	CHECK(fake_class_of(name) == fakeByteString && fake_size(name) == strlen("the decompressed data is larger than the limit")
	      && memcmp(body(name), "the decompressed data is larger than the limit", fake_size(name)) == 0, "name of -2001");
	name = answerOf(pErrorName, 1, (sqInt[]){ I(-1000 - 10) });
	CHECK(fake_class_of(name) == fakeByteString && fake_size(name) > 5, "name of a zstd code");
	free(data);
}

static void
checkShutdown(void)
{
	size_t n = 1 << 20;
	unsigned char *data = malloc(n);
	sqInt src, h, h2, id;

	section = "G6 shutdown";
	for (size_t i = 0; i < n; i++)
		data[i] = (unsigned char)(i * 2654435761u >> 13);
	src = bytes(fakeByteArray, data, n);
	h = intAnswer(pCompressorNew, 4, (sqInt[]){ I(19), I(0), fakeTrueObject, I(-1) });
	id = intAnswer(pSubmit, 6, (sqInt[]){ I(h), src, I(1), I((sqInt)n), fakeTrueObject, I(1) });
	CHECK(shutdown() == 1, "shutdownModule");
	CHECK(async_state(id, NULL, NULL) == -1, "the job is gone");
	CHECK(failureOf(pOutputSize, 1, (sqInt[]){ I(h) }) == PrimErrNotFound, "the stream is gone");
	/* initialised again in the same process (the builtin plugin of the
	   WebAssembly VMs after unloadModule:, whose statics survive): the handle
	   of the earlier load stays stale, and the first new stream, which takes
	   the same slot, gets another handle */
	/* h the first stream of a load, so that h2, the first of the next, takes its slot */
	CHECK(reinit() == 1, "initialiseModule again");
	h = intAnswer(pDecompressorNew, 2, (sqInt[]){ I(1000), I(0) });
	CHECK(shutdown() == 1, "shutdownModule with a stream open");
	CHECK(reinit() == 1, "initialiseModule a third time");
	h2 = intAnswer(pCompressorNew, 4, (sqInt[]){ I(3), I(0), fakeTrueObject, I(-1) });
	CHECK(h2 != h, "the new stream got the handle of the earlier load: %lld", (long long)h2);
	CHECK(failureOf(pOutputSize, 1, (sqInt[]){ I(h) }) == PrimErrNotFound, "the earlier handle after initialiseModule");
	CHECK(failureOf(pSubmit, 6, (sqInt[]){ I(h), src, I(1), I(3), fakeTrueObject, I(1) }) == PrimErrNotFound,
		"a submit to the earlier handle after initialiseModule");
	CHECK(failureOf(pFree, 1, (sqInt[]){ I(h) }) == PrimErrNotFound, "a free of the earlier handle after initialiseModule");
	CHECK(intAnswer(pOutputSize, 1, (sqInt[]){ I(h2) }) == 0, "the new stream");
	CHECK(shutdown() == 1, "shutdownModule again");
	free(data);
}

int
main(void)
{
	struct VirtualMachine *vm = fake_init();

	checkModule(vm);
	checkInfo();
	checkArguments();
	checkSync();
	checkStreams();
	checkShutdown();
	fake_free_all();
	printf("gluetest: %ld checks, %ld failures\n", checks, failures);
	return failures ? 1 : 0;
}
