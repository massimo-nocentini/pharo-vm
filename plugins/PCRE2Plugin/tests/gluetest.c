/* gluetest.c -- tests of the PCRE2Plugin's glue (src/common/PCRE2Plugin.c)
 * against a fake VM (fakevm.c) and the real engine with PCRE2 10.49, built
 * with AddressSanitizer and UndefinedBehaviorSanitizer by run-c-tests.sh
 * (lane glue): once as the glue of a shared library, once with
 * -DSQUEAK_BUILTIN_PLUGIN (GLUE_BUILTIN here), where the primitives are
 * static and found by name in PCRE2Plugin_exports, as the Emscripten VM
 * finds them.  The checks (SPEC 3.2, 3.9, 5.1):
 *
 *   G1  module     setInterpreter, the module name, initialiseModule, the
 *                  16 rows of the builtin table or the 12 accessor depths
 *   G2  info       primitiveInfo (19 slots) and primitiveStatistics (20),
 *                  and the failure of each of their allocations
 *   G3  arity      every primitive with one argument less and one more
 *   G4  compile    answers (handles, statuses, the info words) in the four
 *                  modes, and every check of the contract, alone and in
 *                  pairs where the earlier one wins
 *   G5  scan       known records and headers, widening, the validated
 *                  flag, FULL and its resumption, header [6] clamping, the
 *                  contract checks, random header input words
 *   G6  substitute known results, OVERFLOW and its resumption, both widths,
 *                  the contract checks, the state validation (R9) with
 *                  boundary and random words against an oracle
 *   G7  aliasing   R8: dest == stateWords, buffer == limitsWords,
 *                  infoWords == contextWords, a words subject that is also
 *                  stateWords, and the others
 *   G8  small      free, free-all, name table, error message, UTF-8 count
 *                  and skip, budgets
 *   G9  random     random arguments for every primitive: a valid failure
 *                  code or an answer, never a protocol error, and never a
 *                  write into an object of a class the image never passes
 *                  as an output (a Symbol, a Bitmap, a BoxedFloat64, a
 *                  LargePositiveInteger)
 *   G10 classes    glue-2: every object a primitive writes is of the exact
 *                  class the image passes (info, buffer, state: WordArray;
 *                  dest: ByteString or ByteArray for an 8-bit code,
 *                  WideString for a 32-bit one); any other class of the
 *                  right format and size (WideSymbol, ByteSymbol, Bitmap,
 *                  BoxedFloat64, LargePositiveInteger, a subclass) is `bad
 *                  argument` at step 3, before the integers and offsets,
 *                  with nothing written
 *   G11 inputs     the same parity for every object a primitive reads: a
 *                  pattern, a subject or a replacement is a ByteString, a
 *                  ByteSymbol or a ByteArray (8-bit units), a WideString or
 *                  a WideSymbol (32-bit units), each accepted; a subclass
 *                  of either width (MyString, MyWideString), a
 *                  LargePositiveInteger, a BoxedFloat64, a WordArray, a
 *                  Bitmap, an IntegerArray or a Float32Array is `bad
 *                  argument` at step 3 (before a bad mode, start or state);
 *                  compile's context and the limits of scan and substitute
 *                  are WordArrays exactly (a WideString, WideSymbol,
 *                  Bitmap or IntegerArray of 8 words is refused); the bytes of the UTF-8 count and skip are a
 *                  ByteArray exactly (a ByteString, ByteSymbol, MyString or
 *                  LargePositiveInteger is refused)
 *
 * A failing call must answer, allocate and store nothing, and leave every
 * argument as it was (the bodies are compared byte for byte).  Prints
 * "gluetest: N checks, M failures"; exits 1 on a failure.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fakevm.h"
#include "pcEngine.h"

typedef sqInt (*Primitive)(void);

#ifdef GLUE_BUILTIN
extern void *PCRE2Plugin_exports[][3];
#else
extern const char *getModuleName(void);
extern sqInt initialiseModule(void);
extern sqInt shutdownModule(void);
extern sqInt setInterpreter(struct VirtualMachine *);
extern sqInt primitiveCompile(void), primitiveErrorMessage(void), primitiveFree(void), primitiveFreeAll(void),
	primitiveInfo(void), primitiveNameTable(void), primitiveScan(void), primitiveSetBudgets(void),
	primitiveStatistics(void), primitiveSubstitute(void), primitiveUtf8Count(void), primitiveUtf8Skip(void);
extern signed char primitiveCompileAccessorDepth, primitiveErrorMessageAccessorDepth, primitiveFreeAccessorDepth,
	primitiveFreeAllAccessorDepth, primitiveInfoAccessorDepth, primitiveNameTableAccessorDepth,
	primitiveScanAccessorDepth, primitiveSetBudgetsAccessorDepth, primitiveStatisticsAccessorDepth,
	primitiveSubstituteAccessorDepth, primitiveUtf8CountAccessorDepth, primitiveUtf8SkipAccessorDepth;
extern sqInt primitiveCallbackClose(void), primitiveCallbackInfo(void), primitiveCallbackResume(void),
	primitiveCalloutEnumerate(void), primitiveScanCallouts(void);
extern signed char primitiveCallbackCloseAccessorDepth, primitiveCallbackInfoAccessorDepth,
	primitiveCallbackResumeAccessorDepth, primitiveCalloutEnumerateAccessorDepth, primitiveScanCalloutsAccessorDepth;
#endif

/* PCRE2's option bits (pcre2.h, which the glue's tests do not include) */
#define O_CASELESS 0x8u
#define O_MULTILINE 0x400u
#define O_UCP 0x20000u
#define O_UTF 0x80000u
#define O_NOTEMPTY_ATSTART 0x8u
#define O_NO_JIT 0x2000u
#define O_PARTIAL_HARD 0x20u
#define S_GLOBAL 0x100u
#define S_MATCHED 0x10000u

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

static Primitive pInfo, pStats, pCompile, pScan, pSubst, pFree, pFreeAll, pNames, pMessage, pCount, pSkip, pBudgets;
static Primitive pResume, pClose, pEnumerate, pScanCallouts;
static sqInt (*shutdown)(void);

#ifdef GLUE_BUILTIN
static void *
entry(const char *name)
{
	int i;

	for (i = 0; PCRE2Plugin_exports[i][1]; i++) {
		if (strcmp(PCRE2Plugin_exports[i][1], name) == 0) {
			return PCRE2Plugin_exports[i][2];
		}
	}
	return NULL;
}
#endif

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
barray(const char *s)
{
	return fake_bytes(fakeByteArray, s, strlen(s));
}

/* A WideString of the characters of s (Latin-1) */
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
wordsNew(size_t n)
{
	return fake_new(fakeWordArray, n);
}

static uint32_t *
W(sqInt oop)
{
	return fake_body(oop);
}

/* The context words: newline, bsr, length, parens, extra, JIT, 0, 0 */
static sqInt
context(uint32_t newline, uint32_t extra, uint32_t jit)
{
	sqInt c = wordsNew(8);

	W(c)[0] = newline;
	W(c)[4] = extra;
	W(c)[5] = jit;
	return c;
}

/* The limits words: [3] time slice (0xFFFFFFFF the default), [5] flags */
static sqInt
limitsNew(uint32_t slice, uint32_t flags)
{
	sqInt l = wordsNew(8);

	W(l)[3] = slice;
	W(l)[5] = flags;
	return l;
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
		if (!fake_is_object(oops[i]) || fake_format(oops[i]) < 9) {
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
   no argument; answers the failure code */
static sqInt
failureOf(Primitive p, int nargs, const sqInt *args)
{
	FakeAnswer a;
	Snap s;

	snap(&s, nargs, args);
	a = call(p, nargs, args);
	CHECK(!a.returned, "a failing call answered");
	CHECK(a.allocations == 0 && a.stores == 0, "a failing call made %d objects and %d stores", a.allocations,
	      a.stores);
	CHECK(unchanged(&s), "a failing call changed an argument");
	return a.code;
}

#define EXPECT_FAIL(p, n, args, code, what) do { \
	sqInt got_ = failureOf(p, n, args); \
	CHECK(got_ == (code), "%s: fails with %lld, not %d", what, (long long)got_, (int)(code)); \
} while (0)

static int64_t
compileWith(sqInt pattern, int mode, uint32_t options, sqInt ctx, sqInt info)
{
	sqInt a[5];

	a[0] = pattern;
	a[1] = I(mode);
	a[2] = I(options);
	a[3] = ctx;
	a[4] = info;
	return intAnswer(pCompile, 5, a);
}

/* A handle (checked) */
static int64_t
compile(sqInt pattern, int mode, uint32_t options)
{
	int64_t h = compileWith(pattern, mode, options, context(5, 0, 1), wordsNew(16));

	CHECK(h >= ((int64_t)1 << 56), "compile answers %lld, not a handle", (long long)h);
	return h;
}

static void
scanArgs(sqInt *a, int64_t h, sqInt subject, sqInt start, uint32_t options, sqInt limits, sqInt max, sqInt buffer)
{
	a[0] = I(h);
	a[1] = subject;
	a[2] = I(start);
	a[3] = I(options);
	a[4] = limits;
	a[5] = I(max);
	a[6] = buffer;
}

static sqInt
scan(int64_t h, sqInt subject, sqInt start, uint32_t options, sqInt limits, sqInt max, sqInt buffer)
{
	sqInt a[7];

	scanArgs(a, h, subject, start, options, limits, max, buffer);
	return intAnswer(pScan, 7, a);
}

static void
substArgs(sqInt *a, int64_t h, sqInt subject, sqInt repl, uint32_t options, sqInt limits, sqInt dest, sqInt state)
{
	a[0] = I(h);
	a[1] = subject;
	a[2] = repl;
	a[3] = I(options);
	a[4] = limits;
	a[5] = dest;
	a[6] = state;
}

/* The records of a scan as text: "1 3 4 7" */
static void
records(sqInt buffer, char *out, size_t cap)
{
	uint32_t *b = W(buffer), k = b[0], pairs = b[3], i;
	size_t used = 0;

	out[0] = 0;
	for (i = 0; i < k * pairs * 2 && used + 12 < cap; i++) {
		used += (size_t)snprintf(out + used, cap - used, i ? " %d" : "%d", (int)b[12 + i]);
	}
}

/* A full substitution with dest grown on OVERFLOW; the result as Latin-1
   text (words narrowed) */
static int
substituteAll(int64_t h, sqInt subject, sqInt repl, uint32_t options, int wideDest, size_t destSize,
              char *out, size_t cap, int *overflows)
{
	sqInt limits = limitsNew(0xFFFFFFFFu, 0), state = wordsNew(12), dest, a[7];
	sqInt rc;
	size_t i, n;
	int calls = 0;

	*overflows = 0;
	dest = wideDest ? fake_new(fakeWideString, destSize) : fake_new(fakeByteString, destSize);
	for (;;) {
		substArgs(a, h, subject, repl, options, limits, dest, state);
		rc = intAnswer(pSubst, 7, a);
		if (rc != 1 || ++calls > 1000) {
			break;
		}
		/* OVERFLOW: a larger dest with what is written */
		(*overflows)++;
		{
			size_t need = W(state)[3] + W(state)[5];
			sqInt bigger = wideDest ? fake_new(fakeWideString, need) : fake_new(fakeByteString, need);

			memcpy(fake_body(bigger), fake_body(dest), fake_body_bytes(dest));
			dest = bigger;
		}
	}
	n = W(state)[3];
	for (i = 0; i < n && i + 1 < cap; i++) {
		out[i] = wideDest ? (char)W(dest)[i] : ((char *)fake_body(dest))[i];
	}
	out[i < cap ? i : cap - 1] = 0;
	return (int)rc;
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
		int rows = 0;

		for (rows = 0; PCRE2Plugin_exports[rows][1]; rows++) {
			CHECK(strcmp(PCRE2Plugin_exports[rows][0], "PCRE2Plugin") == 0, "row %d: module %s", rows,
			      (const char *)PCRE2Plugin_exports[rows][0]);
		}
		CHECK(rows == 21, "%d rows in PCRE2Plugin_exports, not 21", rows);
	}
	name = (const char *(*)(void))entry("getModuleName");
	init = (sqInt (*)(void))entry("initialiseModule");
	setInterp = (sqInt (*)(struct VirtualMachine *))entry("setInterpreter");
	shutdown = (sqInt (*)(void))entry("shutdownModule");
	pInfo = (Primitive)entry("primitiveInfo");
	pStats = (Primitive)entry("primitiveStatistics");
	pCompile = (Primitive)entry("primitiveCompile");
	pScan = (Primitive)entry("primitiveScan");
	pSubst = (Primitive)entry("primitiveSubstitute");
	pFree = (Primitive)entry("primitiveFree");
	pFreeAll = (Primitive)entry("primitiveFreeAll");
	pNames = (Primitive)entry("primitiveNameTable");
	pMessage = (Primitive)entry("primitiveErrorMessage");
	pCount = (Primitive)entry("primitiveUtf8Count");
	pSkip = (Primitive)entry("primitiveUtf8Skip");
	pBudgets = (Primitive)entry("primitiveSetBudgets");
	pResume = (Primitive)entry("primitiveCallbackResume");
	pClose = (Primitive)entry("primitiveCallbackClose");
	pEnumerate = (Primitive)entry("primitiveCalloutEnumerate");
	pScanCallouts = (Primitive)entry("primitiveScanCallouts");
	CHECK(pResume && pClose && pEnumerate && pScanCallouts, "a primitive of the callouts is missing from the table");
	CHECK(name && init && setInterp && shutdown && pInfo && pStats && pCompile && pScan && pSubst && pFree
	      && pFreeAll && pNames && pMessage && pCount && pSkip && pBudgets, "a function is missing from the table");
	if (!(name && init && setInterp && shutdown && pInfo && pStats && pCompile && pScan && pSubst && pFree
	      && pFreeAll && pNames && pMessage && pCount && pSkip && pBudgets)) {
		printf("gluetest: cannot go on\n");
		exit(1);
	}
	CHECK(strcmp(name(), "PCRE2Plugin (i)") == 0, "module name %s", name());
#else
	name = getModuleName;
	init = initialiseModule;
	setInterp = setInterpreter;
	shutdown = shutdownModule;
	pInfo = primitiveInfo;
	pStats = primitiveStatistics;
	pCompile = primitiveCompile;
	pScan = primitiveScan;
	pSubst = primitiveSubstitute;
	pFree = primitiveFree;
	pFreeAll = primitiveFreeAll;
	pNames = primitiveNameTable;
	pMessage = primitiveErrorMessage;
	pCount = primitiveUtf8Count;
	pSkip = primitiveUtf8Skip;
	pBudgets = primitiveSetBudgets;
	pResume = primitiveCallbackResume;
	pClose = primitiveCallbackClose;
	pEnumerate = primitiveCalloutEnumerate;
	pScanCallouts = primitiveScanCallouts;
	CHECK(strcmp(name(), "PCRE2Plugin (e)") == 0, "module name %s", name());
	CHECK(primitiveScanCalloutsAccessorDepth == 2 && primitiveCallbackResumeAccessorDepth == 2
	      && primitiveCallbackCloseAccessorDepth == 0 && primitiveCallbackInfoAccessorDepth == 0
	      && primitiveCalloutEnumerateAccessorDepth == 0, "the accessor depths of the callouts' primitives");
	CHECK(primitiveCompileAccessorDepth == 0 && primitiveErrorMessageAccessorDepth == 0
	      && primitiveFreeAccessorDepth == 0 && primitiveFreeAllAccessorDepth == 0 && primitiveInfoAccessorDepth == 0
	      && primitiveNameTableAccessorDepth == 0
	      && primitiveSetBudgetsAccessorDepth == 0 && primitiveStatisticsAccessorDepth == 0
	      && primitiveSubstituteAccessorDepth == 0 && primitiveUtf8CountAccessorDepth == 0
	      && primitiveUtf8SkipAccessorDepth == 0, "an accessor depth is not 0");
#endif
	CHECK(setInterp(vm) == 1, "setInterpreter refuses the proxy");
	CHECK(init() == 1, "initialiseModule");
}


/*** G2 info and statistics ***/

static void
checkInfo(void)
{
	sqInt info, stats;
	FakeAnswer a;
	int i;

	section = "G2 info";
	info = answerOf(pInfo, 0, NULL);
	CHECK(fake_is_object(info) && fake_class_of(info) == fakeArray && fake_size(info) == 19, "info is not an Array of 19");
	if (fake_is_object(info) && fake_size(info) == 19) {
		static const int strings[] = { 1, 2, 3, 5, 6 };
		for (i = 0; i < 19; i++) {
			int isString = 0;
			size_t k;

			for (k = 0; k < sizeof strings / sizeof strings[0]; k++) {
				isString |= strings[k] == i;
			}
			if (isString) {
				CHECK(fake_class_of(fake_slot(info, (size_t)i)) == fakeByteString, "info slot %d is not a ByteString", i + 1);
			} else {
				CHECK(fake_is_int(fake_slot(info, (size_t)i)), "info slot %d is not a SmallInteger", i + 1);
			}
		}
		CHECK(fake_int_value(fake_slot(info, 0)) == 1, "protocol");
		CHECK(fake_size(fake_slot(info, 2)) == 5 && memcmp(fake_body(fake_slot(info, 2)), "10.49", 5) == 0, "version");
		CHECK(fake_int_value(fake_slot(info, 16)) == (1 << 20), "max handles");
	}
	/* every allocation of primitiveInfo may fail: 1 Array + 5 strings */
	for (i = 0; i < 6; i++) {
		fake_set_budget(i, PrimErrNoMemory);
		a = call(pInfo, 0, NULL);
		CHECK(!a.returned && a.code == PrimErrNoMemory, "info with %d allocations: code %lld", i, (long long)a.code);
		CHECK(a.allocations == i + 1, "info with %d allocations asked for %d", i, a.allocations);
	}
	fake_set_budget(-1, PrimErrNoMemory);

	section = "G2 statistics";
	stats = answerOf(pStats, 0, NULL);
	CHECK(fake_is_object(stats) && fake_class_of(stats) == fakeArray && fake_size(stats) == 20, "statistics: not an Array of 20");
	for (i = 0; fake_is_object(stats) && i < 20 && (size_t)i < fake_size(stats); i++) {
		CHECK(fake_is_int(fake_slot(stats, (size_t)i)) && fake_int_value(fake_slot(stats, (size_t)i)) >= 0,
		      "statistics slot %d", i + 1);
	}
	fake_set_budget(0, PrimErrNoMemory);
	a = call(pStats, 0, NULL);
	CHECK(!a.returned && a.code == PrimErrNoMemory && a.stores == 0, "statistics without memory");
	fake_set_budget(-1, PrimErrNoMemory);
}


/*** G3 arity ***/

static void
checkArity(void)
{
	struct { Primitive *p; int n; const char *name; } prims[] = {
		{ &pInfo, 0, "info" }, { &pStats, 0, "statistics" }, { &pCompile, 5, "compile" }, { &pScan, 7, "scan" },
		{ &pSubst, 7, "substitute" }, { &pFree, 1, "free" }, { &pFreeAll, 0, "freeAll" }, { &pNames, 2, "nameTable" },
		{ &pMessage, 1, "errorMessage" }, { &pCount, 3, "utf8Count" }, { &pSkip, 3, "utf8Skip" },
		{ &pBudgets, 2, "setBudgets" }, { &pScanCallouts, 8, "scanCallouts" }
	};
	sqInt args[9];
	size_t k;
	int i;

	section = "G3 arity";
	for (i = 0; i < 9; i++) {
		args[i] = I(0);
	}
	for (k = 0; k < sizeof prims / sizeof prims[0]; k++) {
		EXPECT_FAIL(*prims[k].p, prims[k].n + 1, args, PrimErrBadNumArgs, prims[k].name);
		if (prims[k].n > 0) {
			EXPECT_FAIL(*prims[k].p, prims[k].n - 1, args, PrimErrBadNumArgs, prims[k].name);
		}
	}
}


/*** G4 compile ***/

static void
checkCompile(void)
{
	sqInt info = wordsNew(16), ctx = context(5, 0, 1), a[5], pat, bad;
	uint32_t lambda[] = { 0x3BB }, surrogate[] = { 0xD800 };
	int64_t h;

	section = "G4 compile";
	/* the four modes */
	h = compileWith(bstr("(\\d+)-(?<m>\\d+)"), 0, O_UCP | O_CASELESS, ctx, info);
	CHECK(h >= ((int64_t)1 << 56) && h < ((int64_t)1 << 57), "mode 0: %lld", (long long)h);
	CHECK(W(info)[1] == 2 && W(info)[2] == 1, "mode 0 info: captures %u names %u", W(info)[1], W(info)[2]);
	CHECK(W(info)[14] == 5, "newline in effect %u", W(info)[14]);
	h = compileWith(barray("\xc3\xa9+"), 1, 0, ctx, info);
	CHECK(h >= ((int64_t)1 << 56), "mode 1 ByteArray: %lld", (long long)h);
	CHECK((W(info)[15] & 4) == 0, "a ByteArray pattern in mode 1 is not converted");
	h = compileWith(bstr("\xe9+"), 1, 0, ctx, info);
	CHECK(h >= ((int64_t)1 << 56), "mode 1 ByteString: %lld", (long long)h);
	CHECK((W(info)[15] & 4) != 0, "a ByteString pattern in mode 1 is encoded");
	h = compileWith(wstr("a.c"), 2, O_UCP, ctx, info);
	CHECK(h >= ((int64_t)1 << 56), "mode 2: %lld", (long long)h);
	h = compileWith(fake_words(fakeWideString, lambda, 1), 3, O_UCP, ctx, info);
	CHECK(h >= ((int64_t)1 << 56), "mode 3: %lld", (long long)h);
	/* statuses with the info words */
	h = compileWith(fake_words(fakeWideString, lambda, 1), 0, 0, ctx, info);
	CHECK(h == 3 && W(info)[0] == 0, "lambda in mode 0: %lld at %u", (long long)h, W(info)[0]);
	h = compileWith(fake_words(fakeWideString, surrogate, 1), 1, 0, ctx, info);
	CHECK(h == 3, "a surrogate in mode 1: %lld", (long long)h);
	h = compileWith(bstr("a(b"), 0, 0, ctx, info);
	CHECK(h == 114 && W(info)[0] == 3, "a(b: %lld at %u", (long long)h, W(info)[0]);
	h = compileWith(bstr("(*UTF)a"), 0, 0, ctx, info);
	CHECK(h == 174, "(*UTF) in mode 0: %lld", (long long)h);
	h = compileWith(bstr("a\\Cb"), 0, 0, ctx, info);
	CHECK(h == 183, "\\C: %lld", (long long)h);
	h = compileWith(bstr("(*NO_JIT)a"), 0, 0, ctx, info);
	CHECK(h >= ((int64_t)1 << 56) && W(info)[6] == 1, "(*NO_JIT): info[6] %u", W(info)[6]);

	/* the checks, in the order of the contract */
	pat = bstr("abc");
	a[0] = pat; a[1] = I(0); a[2] = I(0); a[3] = ctx; a[4] = info;
	a[0] = I(3);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "a SmallInteger pattern");
	a[0] = fake_array(fakeArray, NULL, 0);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "an Array pattern");
	a[0] = fake_compiled_method(8);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "a CompiledMethod pattern");
	a[0] = fake_forwarder();
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "a forwarder pattern");
	a[0] = pat;
	a[3] = fake_new(fakeWordArray, 7);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "7 context words");
	a[3] = bstr("12345678");
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "context bytes");
	a[3] = ctx;
	a[4] = fake_new(fakeByteArray, 64);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "info bytes");
	a[4] = ctx;
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "infoWords == contextWords (R8)");
	a[4] = info;
	a[0] = info;
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "infoWords == pattern (R8)");
	a[0] = pat;
	a[1] = bstr("0");
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "a String mode");
	a[1] = I(4);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "mode 4");
	a[1] = I(-1);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "mode -1");
	a[1] = I(0);
	a[2] = I(O_UTF);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "the option UTF");
	a[2] = I(-1);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "options -1");
	a[2] = I((sqInt)1 << 32);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "options 2^32");
	a[2] = I(0x4000000);	/* MATCH_INVALID_UTF in mode 0 */
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "MATCH_INVALID_UTF in mode 0");
	a[2] = I(0);
	bad = context(7, 0, 1);
	a[3] = bad;
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "newline 7");
	bad = context(0, 0x40, 1);
	a[3] = bad;
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "ALLOW_LOOKAROUND_BSK");
	bad = context(0, 0, 2);
	a[3] = bad;
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "JIT word 2");
	bad = context(0, 0, 1);
	W(bad)[7] = 1;
	a[3] = bad;
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "context [7] = 1");
	a[3] = ctx;
	fake_set_immutable(info, 1);
	EXPECT_FAIL(pCompile, 5, a, PrimErrNoModification, "read-only info");
	a[1] = I(9);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "mode 9 before read-only info");
	a[1] = I(0);
	a[4] = fake_new(fakeWordArray, 15);
	fake_set_immutable(a[4], 1);
	EXPECT_FAIL(pCompile, 5, a, PrimErrNoModification, "read-only before short info");
	fake_set_immutable(info, 0);
	a[4] = fake_new(fakeWordArray, 15);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "15 info words");
	/* a read-only pattern and context are fine; a longer info keeps its tail */
	fake_set_immutable(pat, 1);
	fake_set_immutable(ctx, 1);
	a[4] = wordsNew(20);
	W(a[4])[16] = 77;
	W(a[4])[19] = 78;
	h = intAnswer(pCompile, 5, a);
	CHECK(h >= ((int64_t)1 << 56) && W(a[4])[16] == 77 && W(a[4])[19] == 78, "info words beyond 16 are kept");
	fake_set_immutable(pat, 0);
	fake_set_immutable(ctx, 0);
}


/*** G5 scan ***/

static void
checkScan(void)
{
	sqInt buffer = wordsNew(12 + 64), limits = limitsNew(0, 0), a[7], subject, ro;
	int64_t h8, h32, hUtf8;
	char text[256];
	uint32_t pairs;
	int i;

	section = "G5 scan";
	h8 = compile(bstr("\\d+"), 0, 0);
	CHECK(scan(h8, bstr("a12b345"), 0, 0, limits, 16, buffer) == 0, "\\d+ on a12b345");
	records(buffer, text, sizeof text);
	CHECK(W(buffer)[0] == 2 && strcmp(text, "1 3 4 7") == 0 && W(buffer)[3] == 1, "records %s", text);
	CHECK(W(buffer)[1] == 7, "next start %u", W(buffer)[1]);
	/* a ByteSymbol, a ByteArray, a read-only subject */
	CHECK(scan(h8, fake_bytes(fakeByteSymbol, "x9", 2), 0, 0, limits, 16, buffer) == 0 && W(buffer)[0] == 1,
	      "a ByteSymbol");
	CHECK(scan(h8, barray("77"), 1, 0, limits, 16, buffer) == 0 && W(buffer)[0] == 1 && W(buffer)[12] == 1,
	      "a ByteArray from 1");
	ro = bstr("5");
	fake_set_immutable(ro, 1);
	CHECK(scan(h8, ro, 0, 0, limits, 16, buffer) == 0 && W(buffer)[0] == 1, "a read-only subject");
	/* FULL and the resumption */
	CHECK(scan(h8, bstr("1 2 3"), 0, 0, limits, 1, buffer) == 1 && W(buffer)[0] == 1 && W(buffer)[1] == 1,
	      "FULL after one");
	CHECK(scan(h8, bstr("1 2 3"), W(buffer)[1], W(buffer)[2], limits, 16, buffer) == 0 && W(buffer)[0] == 2,
	      "the rest");
	/* the 32-bit code on a WideString and on a ByteString (widened) */
	h32 = compile(wstr("b+"), 2, O_UCP);
	CHECK(scan(h32, wstr("abbc"), 0, 0, limits, 16, buffer) == 0, "b+ on a WideString");
	records(buffer, text, sizeof text);
	CHECK(strcmp(text, "1 3") == 0 && (W(buffer)[4] & 8) == 0, "WideString records %s flags %u", text, W(buffer)[4]);
	CHECK(scan(h32, bstr("abbc"), 0, 0, limits, 16, buffer) == 0, "b+ on a ByteString");
	records(buffer, text, sizeof text);
	CHECK(strcmp(text, "1 3") == 0 && (W(buffer)[4] & 8) != 0, "widened records %s flags %u", text, W(buffer)[4]);
	/* the validated flag: only for a read-only subject of a UTF code */
	hUtf8 = compile(barray("."), 1, 0);
	subject = barray("\xc3\xa9x");
	fake_set_immutable(subject, 1);
	CHECK(scan(hUtf8, subject, 0, 0, limitsNew(0, 4), 16, buffer) == 0 && (W(buffer)[4] & 64) != 0
	      && W(buffer)[0] == 2, "validated on a read-only subject: flags %u", W(buffer)[4]);
	CHECK(scan(hUtf8, subject, 1, 0, limitsNew(0, 4), 16, buffer) == -36 && (W(buffer)[4] & 64) == 0,
	      "mid-character start: flag ignored, -36");
	fake_set_immutable(subject, 0);
	CHECK(scan(hUtf8, subject, 0, 0, limitsNew(0, 4), 16, buffer) == 0 && (W(buffer)[4] & 64) == 0,
	      "validated ignored on a writable subject");
	/* header [6] in is clamped to Wmax = clamp(L / 1000, 1, 65536) */
	{
		sqInt lim = limitsNew(0xFFFFFFFFu, 0);

		W(lim)[0] = 5000;
		W(buffer)[6] = 0xFFFFFFFFu;
		scan(h8, bstr("a1"), 0, 0, lim, 16, buffer);
		CHECK(W(buffer)[6] >= 1 && W(buffer)[6] <= 5, "header [6] out %u with a match limit of 5000", W(buffer)[6]);
	}

	/* the checks, in the order of the contract */
	subject = bstr("a12");
	scanArgs(a, h8, subject, 0, 0, limits, 4, buffer);
	a[0] = bstr("1");
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "a String handle");
	a[0] = I(12345);
	EXPECT_FAIL(pScan, 7, a, PrimErrNotFound, "a forged handle");
	a[0] = I(h8 ^ ((int64_t)1 << 40));
	EXPECT_FAIL(pScan, 7, a, PrimErrNotFound, "a handle of another nonce");
	a[0] = I(h8 ^ ((int64_t)1 << 20));
	EXPECT_FAIL(pScan, 7, a, PrimErrNotFound, "a handle of another generation");
	a[0] = I(h8);
	a[1] = fake_array(fakeArray, NULL, 0);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "an Array subject");
	a[1] = wstr("a12");
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "a WideString subject for an 8-bit code");
	a[1] = subject;
	a[4] = fake_new(fakeWordArray, 7);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "7 limit words");
	a[4] = limits;
	a[6] = fake_new(fakeWordArray, 11);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "11 buffer words");
	a[6] = fake_new(fakeByteArray, 400);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "a bytes buffer");
	a[6] = limits;
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "buffer == limitsWords (R8)");
	a[6] = buffer;
	a[2] = bstr("0");
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "a String start");
	a[2] = I(0);
	a[3] = I(O_PARTIAL_HARD);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "PARTIAL_HARD");
	a[3] = I(-1);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "options -1");
	a[3] = I(0);
	a[5] = I(0);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "max 0");
	a[5] = I(65536);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "max 65536");
	a[5] = I(4);
	a[4] = limitsNew(0, 8);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "limits flag 8");
	a[4] = limitsNew(0, 0);
	W(a[4])[6] = 1;
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "limits [6] = 1");
	a[4] = limits;
	a[2] = I(-1);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadIndex, "start -1");
	a[2] = I(4);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadIndex, "start 4 of 3");
	a[3] = I(O_PARTIAL_HARD);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "bad options before a bad start");
	a[3] = I(0);
	a[2] = I(3);
	W(buffer)[8] = 2;
	EXPECT_FAIL(pScan, 7, a, PrimErrBadIndex, "header [8] = 2");
	W(buffer)[8] = 0;
	fake_set_immutable(buffer, 1);
	EXPECT_FAIL(pScan, 7, a, PrimErrNoModification, "a read-only buffer");
	a[2] = I(4);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadIndex, "a bad start before a read-only buffer");
	a[2] = I(0);
	a[5] = I(40);
	EXPECT_FAIL(pScan, 7, a, PrimErrNoModification, "read-only before too small");
	fake_set_immutable(buffer, 0);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "a buffer too small for 40 records");
	a[5] = I(32);
	CHECK(intAnswer(pScan, 7, a) == 0, "a buffer of exactly 12 + 32 * 2 words");
	pairs = W(buffer)[3];
	CHECK(pairs == 1, "pairs %u", pairs);
	CHECK(answerOf(pFree, 1, a) == fakeTrueObject, "free");
	a[5] = I(4);
	EXPECT_FAIL(pScan, 7, a, PrimErrNotFound, "a freed handle");

	/* random header input words: [8] other than 0 or 1 fails with nothing
	   written, anything in [6] is clamped, the other input slots are
	   ignored */
	h8 = compile(bstr("a"), 0, 0);
	for (i = 0; i < 2000; i++) {
		uint32_t k;

		for (k = 0; k < 12; k++) {
			W(buffer)[k] = below(4) == 0 ? (uint32_t)next() : below(3);
		}
		scanArgs(a, h8, bstr("banana"), below(8), 0, limitsNew(below(2) ? 0xFFFFFFFFu : 0, 0), 1 + below(3), buffer);
		if (W(buffer)[8] > 1 || fake_int_value(a[2]) > 6) {
			EXPECT_FAIL(pScan, 7, a, PrimErrBadIndex, "random header [8] or start");
		} else {
			sqInt rc = intAnswer(pScan, 7, a);

			CHECK(rc == 0 || rc == 1, "random header: answer %lld", (long long)rc);
			CHECK(W(buffer)[6] >= 1 && W(buffer)[6] <= 65536 && W(buffer)[8] == 0, "random header: [6] %u [8] %u",
			      W(buffer)[6], W(buffer)[8]);
		}
	}
}


/*** G6 substitute ***/

/* The oracle of the state validation (SPEC 3.9.5) */
static int
stateValid(const uint32_t *s, size_t length, size_t destUnits)
{
	return s[2] <= s[0] && s[0] <= length && s[3] <= destUnits && (s[1] == 0 || s[1] == O_NOTEMPTY_ATSTART)
	    && s[9] <= 1 && s[10] <= 1 && s[4] <= length + 1 && s[7] <= 65536;
}

static void
checkSubstitute(void)
{
	char out[256];
	sqInt a[7], subject, repl, limits = limitsNew(0xFFFFFFFFu, 0), dest, state;
	int64_t h, h32;
	int overflows, rc, i;

	section = "G6 substitute";
	h = compile(bstr("(\\d+)-(\\d+)-(\\d+)"), 0, 0);
	rc = substituteAll(h, bstr("date 2026-12-02"), bstr("$3/$2/$1"), S_GLOBAL, 0, 64, out, sizeof out, &overflows);
	CHECK(rc == 0 && strcmp(out, "date 02/12/2026") == 0 && overflows == 0, "date: %d '%s'", rc, out);
	rc = substituteAll(h, bstr("date 2026-12-02"), bstr("$3/$2/$1"), S_GLOBAL, 0, 0, out, sizeof out, &overflows);
	CHECK(rc == 0 && strcmp(out, "date 02/12/2026") == 0 && overflows > 0, "date from an empty dest: %d '%s' %d", rc,
	      out, overflows);
	h = compile(bstr("x*"), 0, 0);
	rc = substituteAll(h, bstr("abc"), bstr("-"), S_GLOBAL, 0, 3, out, sizeof out, &overflows);
	CHECK(rc == 0 && strcmp(out, "-a-b-c-") == 0, "x*: %d '%s'", rc, out);
	h = compile(bstr("b*"), 0, 0);
	rc = substituteAll(h, bstr("abc"), bstr("-"), S_GLOBAL, 0, 1, out, sizeof out, &overflows);
	CHECK(rc == 0 && strcmp(out, "-a--c-") == 0, "b*: %d '%s'", rc, out);
	rc = substituteAll(h, bstr("abc"), bstr("-"), 0, 0, 16, out, sizeof out, &overflows);
	CHECK(rc == 0 && strcmp(out, "-abc") == 0, "b* first only: %d '%s'", rc, out);
	h32 = compile(wstr("\\d"), 2, O_UCP);
	rc = substituteAll(h32, wstr("a1b2"), bstr("<$0>"), S_GLOBAL, 1, 2, out, sizeof out, &overflows);
	CHECK(rc == 0 && strcmp(out, "a<1>b<2>") == 0, "32-bit with a byte replacement: %d '%s'", rc, out);
	rc = substituteAll(h32, bstr("a1b2"), wstr("#"), S_GLOBAL, 1, 16, out, sizeof out, &overflows);
	CHECK(rc == 0 && strcmp(out, "a#b#") == 0, "32-bit on a ByteString: %d '%s'", rc, out);
	rc = substituteAll(h32, wstr("a1"), bstr("$9"), S_GLOBAL, 1, 16, out, sizeof out, &overflows);
	CHECK(rc == -49, "unknown group: %d", rc);

	/* the checks, in the order of the contract */
	subject = bstr("a1b2");
	repl = bstr("-");
	dest = fake_new(fakeByteString, 16);
	state = wordsNew(12);
	h = compile(bstr("\\d"), 0, 0);
	substArgs(a, h, subject, repl, S_GLOBAL, limits, dest, state);
	CHECK(intAnswer(pSubst, 7, a) == 0 && W(state)[3] == 4 && memcmp(fake_body(dest), "a-b-", 4) == 0, "a-b-");
	memset(W(state), 0, 48);
	a[0] = I(-5);
	EXPECT_FAIL(pSubst, 7, a, PrimErrNotFound, "handle -5");
	a[0] = I(h);
	a[1] = I(5);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "a SmallInteger subject");
	a[1] = subject;
	a[2] = wstr("-");
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "a words replacement for an 8-bit code");
	a[2] = repl;
	a[5] = wordsNew(16);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "a words dest for an 8-bit code");
	a[5] = fake_new(fakeWordArray, 16);
	a[0] = I(h32);
	a[1] = wstr("a1");
	a[5] = bstr("0123456789");
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "a bytes dest for a 32-bit code");
	a[0] = I(h);
	a[1] = subject;
	a[5] = dest;
	a[6] = wordsNew(11);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "11 state words");
	a[6] = state;
	a[3] = I(S_MATCHED);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "SUBSTITUTE_MATCHED");
	a[3] = I(O_PARTIAL_HARD);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "PARTIAL_HARD");
	a[3] = I(S_GLOBAL);
	{
		static const struct { int slot; uint32_t value; const char *what; } bad[] = {
			{ 3, 17, "[3] = dest units + 1" }, { 2, 1, "[2] > [0]" }, { 0, 5, "[0] > length" },
			{ 1, 1, "[1] = 1" }, { 9, 2, "[9] = 2" }, { 10, 2, "[10] = 2" }, { 4, 6, "[4] = length + 2" },
			{ 7, 65537, "[7] = 65537" }
		};
		size_t k;

		for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
			memset(W(state), 0, 48);
			W(state)[bad[k].slot] = bad[k].value;
			EXPECT_FAIL(pSubst, 7, a, PrimErrBadIndex, bad[k].what);
		}
		memset(W(state), 0, 48);
		W(state)[3] = 16;
		W(state)[4] = 5;
		W(state)[7] = 65536;
		W(state)[5] = W(state)[6] = W(state)[8] = W(state)[11] = 0xFFFFFFFFu;	/* ignored on input */
		rc = (int)intAnswer(pSubst, 7, a);
		CHECK(rc == 0 || rc == 1, "the boundary state: %d", rc);
	}
	memset(W(state), 0, 48);
	fake_set_immutable(dest, 1);
	EXPECT_FAIL(pSubst, 7, a, PrimErrNoModification, "a read-only dest");
	W(state)[9] = 2;
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadIndex, "a bad state before a read-only dest");
	W(state)[9] = 0;
	fake_set_immutable(dest, 0);
	fake_set_immutable(state, 1);
	EXPECT_FAIL(pSubst, 7, a, PrimErrNoModification, "a read-only state");
	fake_set_immutable(state, 0);

	/* random and boundary state words against the oracle */
	for (i = 0; i < 4000; i++) {
		static const char *subjects[] = { "", "1", "a1b2", "xx99yy" };
		const char *s = subjects[below(4)];
		size_t length = strlen(s), destUnits = below(8), k;
		uint32_t words[12];

		for (k = 0; k < 12; k++) {
			uint32_t choice[] = { 0, 1, (uint32_t)length, (uint32_t)length + 1, (uint32_t)length + 2,
			                      (uint32_t)destUnits, (uint32_t)destUnits + 1, O_NOTEMPTY_ATSTART, 65536, 65537,
			                      (uint32_t)next() };
			words[k] = below(3) == 0 ? choice[below(11)] : 0;
		}
		if (below(2)) {
			words[2] = words[0] < words[2] ? words[0] : words[2];
		}
		dest = fake_new(fakeByteString, destUnits);
		state = fake_words(fakeWordArray, words, 12);
		substArgs(a, h, bstr(s), repl, below(2) ? S_GLOBAL : 0, limits, dest, state);
		if (!stateValid(words, length, destUnits)) {
			EXPECT_FAIL(pSubst, 7, a, PrimErrBadIndex, "a random invalid state");
		} else {
			rc = (int)intAnswer(pSubst, 7, a);
			CHECK(rc == 0 || rc == 1, "a random valid state: %d", rc);
			{
				uint32_t out[12];

				/* the out state is a valid in state, counting the
				   substitutions of this call only (the random count in
				   [4] was not one of a real operation) */
				memcpy(out, W(state), sizeof out);
				out[4] -= words[4];
				CHECK(stateValid(out, length, destUnits), "the state out is valid: %u %u %u %u %u %u %u %u",
				      out[0], out[1], out[2], out[3], out[4], out[7], out[9], out[10]);
			}
		}
	}
}


/*** G7 aliasing (R8) ***/

static void
checkAliasing(void)
{
	sqInt a[7], s32, limits = limitsNew(0, 0), state = wordsNew(12), buffer = wordsNew(40);
	int64_t h32 = compile(wstr("a"), 2, 0), h8 = compile(bstr("a"), 0, 0);

	section = "G7 aliasing";
	s32 = fake_new(fakeWideString, 16);	/* a words subject (all 0), a valid dest class too */
	substArgs(a, h32, s32, wstr("b"), 0, limits, state, state);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "dest == stateWords");
	substArgs(a, h32, state, wstr("b"), 0, limits, fake_new(fakeWideString, 8), state);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "a words subject that is also stateWords");
	substArgs(a, h32, s32, state, 0, limits, fake_new(fakeWideString, 8), state);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "a replacement that is also stateWords");
	substArgs(a, h32, s32, wstr("b"), 0, state, fake_new(fakeWideString, 8), state);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "limitsWords that is also stateWords");
	substArgs(a, h32, s32, wstr("b"), 0, limits, s32, state);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "dest == subject");
	{
		sqInt r = wstr("b");

		substArgs(a, h32, s32, r, 0, limits, r, state);
		EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "dest == replacement");
	}
	substArgs(a, h32, s32, wstr("b"), 0, limits, limits, state);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "dest == limitsWords");
	{
		sqInt b = bstr("aaa");

		substArgs(a, h8, b, b, 0, limits, fake_new(fakeByteString, 8), state);
		CHECK(intAnswer(pSubst, 7, a) == 0, "subject == replacement is fine");
		memset(W(state), 0, 48);
	}
	scanArgs(a, h8, bstr("a"), 0, 0, buffer, 1, buffer);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "buffer == limitsWords");
	scanArgs(a, h32, buffer, 0, 0, limits, 1, buffer);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "buffer == subject");
	/* subject == limitsWords: a WordArray is no subject (G11), whatever the
	   aliasing */
	scanArgs(a, h32, limits, 0, 0, limits, 1, buffer);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "a WordArray subject that is also limitsWords");
}


/*** G8 small primitives ***/

static void
checkSmall(void)
{
	sqInt a[3], names, msg, stats;
	int64_t h, h2;
	const unsigned char *t;

	section = "G8 free";
	h = compile(bstr("q"), 0, 0);
	a[0] = I(h);
	CHECK(answerOf(pFree, 1, a) == fakeTrueObject, "free a live code");
	CHECK(answerOf(pFree, 1, a) == fakeFalseObject, "free it again");
	a[0] = I(-7);
	CHECK(answerOf(pFree, 1, a) == fakeFalseObject, "free -7");
	a[0] = bstr("x");
	EXPECT_FAIL(pFree, 1, a, PrimErrBadArgument, "free a String");

	section = "G8 freeAll";
	h = compile(bstr("q"), 0, 0);
	h2 = compile(wstr("q"), 2, 0);
	CHECK(intAnswer(pFreeAll, 0, NULL) >= 2, "freeAll");
	stats = answerOf(pStats, 0, NULL);
	CHECK(fake_int_value(fake_slot(stats, 0)) == 0, "no live handle after freeAll");
	a[0] = I(h);
	a[1] = fake_new(fakeByteArray, 8);
	EXPECT_FAIL(pNames, 2, a, PrimErrNotFound, "a handle from before freeAll");
	a[0] = I(h2);
	EXPECT_FAIL(pNames, 2, a, PrimErrNotFound, "a 32-bit handle from before freeAll");

	section = "G8 nameTable";
	h = compile(bstr("(?<y>\\d{4})-(?<m>\\d\\d)"), 0, 0);
	names = fake_new(fakeByteArray, 64);
	a[0] = I(h);
	a[1] = names;
	{
		sqInt n = intAnswer(pNames, 2, a);

		t = fake_body(names);
		/* two entries of 2 + "m" + NUL = 4 bytes, sorted by name */
		CHECK(n == 8 && t[0] == 0 && t[1] == 2 && t[2] == 'm' && t[4] == 0 && t[5] == 1 && t[6] == 'y',
		      "8-bit name table: %lld bytes", (long long)n);
	}
	h2 = compile(wstr("(?<ab>x)"), 2, 0);
	a[0] = I(h2);
	{
		sqInt n = intAnswer(pNames, 2, a);
		const uint32_t *u = fake_body(names);

		CHECK(n == 16 && u[0] == 1 && u[1] == 'a' && u[2] == 'b' && u[3] == 0, "32-bit name table: %lld bytes",
		      (long long)n);
	}
	a[1] = fake_new(fakeByteArray, 15);
	EXPECT_FAIL(pNames, 2, a, PrimErrBadArgument, "a ByteArray of 15 for 16 bytes");
	a[1] = wordsNew(8);
	EXPECT_FAIL(pNames, 2, a, PrimErrBadArgument, "a WordArray");
	a[1] = fake_new(fakeByteString, 64);
	EXPECT_FAIL(pNames, 2, a, PrimErrBadArgument, "a ByteString (glue-2)");
	a[1] = fake_new(fakeLargePositiveInteger, 64);
	EXPECT_FAIL(pNames, 2, a, PrimErrBadArgument, "a LargePositiveInteger (glue-2)");
	a[1] = fake_new(fakeByteSymbol, 64);
	fake_set_immutable(a[1], 1);
	EXPECT_FAIL(pNames, 2, a, PrimErrBadArgument, "a read-only ByteSymbol: the class first (glue-2)");
	a[1] = fake_new(fakeByteArray, 64);
	fake_set_immutable(a[1], 1);
	EXPECT_FAIL(pNames, 2, a, PrimErrNoModification, "a read-only ByteArray");
	a[0] = I(compile(bstr("x"), 0, 0));
	a[1] = fake_new(fakeByteArray, 0);
	CHECK(intAnswer(pNames, 2, a) == 0, "no names, an empty ByteArray");

	section = "G8 errorMessage";
	a[0] = I(114);
	msg = answerOf(pMessage, 1, a);
	CHECK(fake_class_of(msg) == fakeByteString && fake_size(msg) == strlen("missing closing parenthesis")
	      && memcmp(fake_body(msg), "missing closing parenthesis", fake_size(msg)) == 0, "message of 114");
	a[0] = I(-47);
	msg = answerOf(pMessage, 1, a);
	CHECK(fake_class_of(msg) == fakeByteString && fake_size(msg) > 10, "message of -47");
	a[0] = I(54321);
	CHECK(answerOf(pMessage, 1, a) == fakeNil, "message of 54321 is nil");
	a[0] = I((sqInt)1 << 40);
	CHECK(answerOf(pMessage, 1, a) == fakeNil, "message of 2^40 is nil");
	a[0] = fake_array(fakeArray, NULL, 0);
	EXPECT_FAIL(pMessage, 1, a, PrimErrBadArgument, "message of an Array");
	a[0] = I(114);
	fake_set_budget(0, PrimErrNoMemory);
	{
		FakeAnswer f = call(pMessage, 1, a);

		CHECK(!f.returned && f.code == PrimErrNoMemory, "message without memory");
	}
	fake_set_budget(-1, PrimErrNoMemory);

	section = "G8 utf8";
	a[0] = barray("a\xc3\xa9\xe2\x82\xac" "b");	/* a e-acute euro b: 7 bytes, 4 characters */
	a[1] = I(0);
	a[2] = I(7);
	CHECK(intAnswer(pCount, 3, a) == 4, "count 0..7");
	a[1] = I(3);
	CHECK(intAnswer(pCount, 3, a) == 2, "count 3..7");
	a[1] = I(2);
	/* from inside e-acute: its stray continuation byte is a character (U+FFFD in PCRE2Utf8 class>>decode:) */
	CHECK(intAnswer(pCount, 3, a) == 3, "count 2..7");
	a[1] = I(3);
	a[2] = I(2);
	EXPECT_FAIL(pCount, 3, a, PrimErrBadIndex, "count 3..2");
	a[1] = I(0);
	a[2] = I(8);
	EXPECT_FAIL(pCount, 3, a, PrimErrBadIndex, "count 0..8");
	a[1] = I(-1);
	a[2] = I(2);
	EXPECT_FAIL(pCount, 3, a, PrimErrBadIndex, "count -1..2");
	a[1] = bstr("0");
	EXPECT_FAIL(pCount, 3, a, PrimErrBadArgument, "count from a String");
	a[0] = wordsNew(2);
	a[1] = I(0);
	EXPECT_FAIL(pCount, 3, a, PrimErrBadArgument, "count of a WordArray");
	a[0] = barray("a\xc3\xa9\xe2\x82\xac" "b");
	a[1] = I(0);
	a[2] = I(2);
	CHECK(intAnswer(pSkip, 3, a) == 3, "skip 2 from 0");
	a[2] = I(100);
	CHECK(intAnswer(pSkip, 3, a) == 7, "skip 100 stops at the end");
	a[1] = I(7);
	a[2] = I(1);
	CHECK(intAnswer(pSkip, 3, a) == 7, "skip from the end");
	a[1] = I(8);
	EXPECT_FAIL(pSkip, 3, a, PrimErrBadIndex, "skip from 8");
	a[2] = I(-1);
	EXPECT_FAIL(pSkip, 3, a, PrimErrBadArgument, "skip -1 (before the bad index)");
	a[1] = I(0);
	a[2] = I((sqInt)1 << 59);
	CHECK(intAnswer(pSkip, 3, a) == 7, "skip 2^59");

	section = "G8 budgets";
	a[0] = I(1 << 20);
	a[1] = I(1 << 20);
	CHECK(answerOf(pBudgets, 2, a) == fakeTrueObject, "budgets 1 MiB");
	{
		sqInt info = answerOf(pInfo, 0, NULL);

		CHECK(fake_int_value(fake_slot(info, 14)) == (1 << 20) && fake_int_value(fake_slot(info, 15)) == (1 << 20),
		      "info shows the budgets");
	}
	a[0] = I(-1);
	EXPECT_FAIL(pBudgets, 2, a, PrimErrBadArgument, "budget -1");
	a[0] = I(0);
	a[1] = bstr("x");
	EXPECT_FAIL(pBudgets, 2, a, PrimErrBadArgument, "budget a String");
	a[1] = I(0);
	CHECK(answerOf(pBudgets, 2, a) == fakeTrueObject, "budgets back to the defaults");
}


/*** G10 exact classes of the outputs (glue-2) ***/

/* A words object of class cls and n units, filled with a mark; a
   BoxedFloat64 is made by fake_boxed_float and pretends n units, so that
   only its class can refuse it */
static sqInt
wordsOfClass(sqInt cls, size_t n)
{
	sqInt oop;

	if (cls == fakeBoxedFloat) {
		oop = fake_boxed_float(1.0e300);
		fake_pretend_bytes(oop, n * 4);
		return oop;
	}
	oop = fake_new(cls, n);
	memset(fake_body(oop), 0, n * 4);
	return oop;
}

static void
checkClasses(void)
{
	/* the words classes refused for info, buffer, state and a 32-bit dest
	   (each of format 10, the format of a WordArray and a WideString) */
	sqInt wordClasses[5], byteClasses[3], a[7], limits = limitsNew(0xFFFFFFFFu, 0), ctx = context(5, 0, 1);
	sqInt subject, repl, dest, state, buffer, wideSymbolClass;
	int64_t h8, h32;
	size_t k;
	char what[128];

	section = "G10 classes";
	wideSymbolClass = fakeWideSymbol;
	wordClasses[0] = wideSymbolClass;
	wordClasses[1] = fakeBitmap;
	wordClasses[2] = fakeIntegerArray;
	wordClasses[3] = fakeBoxedFloat;
	wordClasses[4] = fakeFloat32Array;
	byteClasses[0] = fakeByteSymbol;
	byteClasses[1] = fakeLargePositiveInteger;
	byteClasses[2] = fakeMyString;

	/* compile's info: a WordArray exactly */
	for (k = 0; k < 5; k++) {
		a[0] = bstr("(a)(b)");
		a[1] = I(0);
		a[2] = I(0);
		a[3] = ctx;
		a[4] = wordsOfClass(wordClasses[k], 16);
		snprintf(what, sizeof what, "a %s as info", fake_class_name(wordClasses[k]));
		EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, what);
		a[4] = fake_new(fakeWideString, 16);
		EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "a WideString as info");
	}
	/* the class is step 3: before the mode (step 4) */
	a[1] = I(9);
	a[4] = wordsOfClass(wideSymbolClass, 16);
	EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "a WideSymbol info before mode 9");
	a[1] = I(0);
	a[4] = wordsNew(16);
	CHECK(intAnswer(pCompile, 5, a) >= ((sqInt)1 << 56), "a WordArray as info");

	/* scan's buffer: a WordArray exactly */
	h8 = compile(bstr("\\d"), 0, 0);
	h32 = compile(wstr("\\d"), 2, 0);
	for (k = 0; k < 5; k++) {
		buffer = wordsOfClass(wordClasses[k], 12 + 16);
		scanArgs(a, h8, bstr("a1b2"), 0, 0, limits, 8, buffer);
		snprintf(what, sizeof what, "a %s as the scan buffer", fake_class_name(wordClasses[k]));
		EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, what);
		/* before a bad start and a bad header [8] (step 4) */
		a[2] = I(99);
		EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "a buffer of another class before a bad start");
	}
	buffer = fake_new(fakeWideString, 12 + 16);
	scanArgs(a, h32, wstr("a1b2"), 0, 0, limits, 8, buffer);
	EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "a WideString as the scan buffer");
	buffer = wordsNew(12 + 16);
	scanArgs(a, h32, wstr("a1b2"), 0, 0, limits, 8, buffer);
	CHECK(intAnswer(pScan, 7, a) == 0 && W(buffer)[0] == 2, "a WordArray as the scan buffer");

	/* substitute's state: a WordArray exactly */
	subject = bstr("a1b2");
	repl = bstr("-");
	for (k = 0; k < 5; k++) {
		state = wordsOfClass(wordClasses[k], 12);
		substArgs(a, h8, subject, repl, S_GLOBAL, limits, fake_new(fakeByteString, 16), state);
		snprintf(what, sizeof what, "a %s as the state", fake_class_name(wordClasses[k]));
		EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, what);
	}
	state = fake_new(fakeWideString, 12);
	substArgs(a, h8, subject, repl, S_GLOBAL, limits, fake_new(fakeByteString, 16), state);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "a WideString as the state");

	/* the 8-bit dest: a ByteString or a ByteArray exactly */
	for (k = 0; k < 3; k++) {
		dest = k == 1 ? fake_large((const uint8_t *)"\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x10", 13, 0)
		              : fake_bytes(byteClasses[k], "0123456789abcdefghij", 20);
		state = wordsNew(12);
		substArgs(a, h8, subject, repl, S_GLOBAL, limits, dest, state);
		snprintf(what, sizeof what, "a %s as the 8-bit dest", fake_class_name(byteClasses[k]));
		EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, what);
		W(state)[9] = 2;	/* a bad state is step 4 */
		EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "an 8-bit dest of another class before a bad state");
	}
	{
		sqInt accepted[2];

		accepted[0] = fakeByteString;
		accepted[1] = fakeByteArray;
		for (k = 0; k < 2; k++) {
			dest = fake_new(accepted[k], 16);
			state = wordsNew(12);
			substArgs(a, h8, subject, repl, S_GLOBAL, limits, dest, state);
			CHECK(intAnswer(pSubst, 7, a) == 0 && W(state)[3] == 4 && memcmp(fake_body(dest), "a-b-", 4) == 0,
			      "a %s as the 8-bit dest", fake_class_name(accepted[k]));
		}
	}

	/* the 32-bit dest: a WideString exactly */
	for (k = 0; k < 5; k++) {
		dest = wordsOfClass(wordClasses[k], 16);
		state = wordsNew(12);
		substArgs(a, h32, wstr("a1b2"), wstr("-"), S_GLOBAL, limits, dest, state);
		snprintf(what, sizeof what, "a %s as the 32-bit dest", fake_class_name(wordClasses[k]));
		EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, what);
	}
	dest = wordsNew(16);
	state = wordsNew(12);
	substArgs(a, h32, wstr("a1b2"), wstr("-"), S_GLOBAL, limits, dest, state);
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "a WordArray as the 32-bit dest");
	dest = fake_new(fakeWideString, 16);
	substArgs(a, h32, wstr("a1b2"), wstr("-"), S_GLOBAL, limits, dest, state);
	CHECK(intAnswer(pSubst, 7, a) == 0 && W(state)[3] == 4 && W(dest)[1] == '-', "a WideString as the 32-bit dest");

	/* a read-only object of a refused class is still `bad argument` (step 3
	   before step 5) */
	dest = fake_bytes(fakeByteSymbol, "0123456789abcdef", 16);
	fake_set_immutable(dest, 1);
	substArgs(a, h8, subject, repl, S_GLOBAL, limits, dest, wordsNew(12));
	EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, "a read-only ByteSymbol as the 8-bit dest");
	CHECK(answerOf(pFree, 1, (a[0] = I(h8), a)) == fakeTrueObject, "free h8");
	CHECK(answerOf(pFree, 1, (a[0] = I(h32), a)) == fakeTrueObject, "free h32");
}


/*** G11 exact classes of the inputs ***/

/* Whether instances of cls have 32-bit units (format 10) */
static int
isWordsClass(sqInt cls)
{
	return cls == fakeWideString || cls == fakeWideSymbol || cls == fakeBoxedFloat || cls == fakeWordArray
	    || cls == fakeBitmap || cls == fakeIntegerArray || cls == fakeFloat32Array
	    || strcmp(fake_class_name(cls), "MyWideString") == 0;
}

/* An object of class cls holding the Latin-1 text s: bytes for a bytes
   class, one word per character for a words class; a BoxedFloat64 is made
   by fake_boxed_float, with its own 2 words (a glue that took it would read
   them, never past them), a LargePositiveInteger by fake_large */
static sqInt
textOfClass(sqInt cls, const char *s)
{
	size_t n = strlen(s), i;
	sqInt oop;

	if (cls == fakeBoxedFloat) {
		return fake_boxed_float(1.0e300);
	}
	if (cls == fakeLargePositiveInteger) {
		return fake_large((const uint8_t *)s, n, 0);
	}
	if (!isWordsClass(cls)) {
		return fake_bytes(cls, s, n);
	}
	oop = fake_new(cls, n);
	for (i = 0; i < n; i++) {
		W(oop)[i] = (unsigned char)s[i];
	}
	return oop;
}

static void
checkInputClasses(void)
{
	sqInt myWideString = fake_class("MyWideString", 10, 0);
	sqInt bytesOk[3], wordsOk[2], refused[8], wordArrayRefused[4], byteArrayRefused[4];
	sqInt a[7], ctx = context(5, 0, 1), limits = limitsNew(0xFFFFFFFFu, 0), info, buffer, dest, state, obj;
	int64_t h8, h32, h;
	size_t k;
	char what[160];

	section = "G11 inputs";
	bytesOk[0] = fakeByteString;
	bytesOk[1] = fakeByteSymbol;
	bytesOk[2] = fakeByteArray;
	wordsOk[0] = fakeWideString;
	wordsOk[1] = fakeWideSymbol;
	refused[0] = fakeMyString;
	refused[1] = myWideString;
	refused[2] = fakeLargePositiveInteger;
	refused[3] = fakeBoxedFloat;
	refused[4] = fakeWordArray;
	refused[5] = fakeBitmap;
	refused[6] = fakeIntegerArray;
	refused[7] = fakeFloat32Array;
	wordArrayRefused[0] = fakeWideString;
	wordArrayRefused[1] = fakeWideSymbol;
	wordArrayRefused[2] = fakeBitmap;
	wordArrayRefused[3] = fakeIntegerArray;	/* a BoxedFloat64 has 2 words: too short anyway */
	byteArrayRefused[0] = fakeByteString;
	byteArrayRefused[1] = fakeByteSymbol;
	byteArrayRefused[2] = fakeMyString;
	byteArrayRefused[3] = fakeLargePositiveInteger;

	/* compile's pattern: the five classes are accepted in mode 0 and mode 2 */
	for (k = 0; k < 5; k++) {
		sqInt cls = k < 3 ? bytesOk[k] : wordsOk[k - 3];
		int mode;

		for (mode = 0; mode <= 2; mode += 2) {
			info = wordsNew(16);
			h = compileWith(textOfClass(cls, "a(b)"), mode, 0, ctx, info);
			CHECK(h >= ((int64_t)1 << 56) && W(info)[1] == 1, "a %s pattern in mode %d: %lld",
			      fake_class_name(cls), mode, (long long)h);
			a[0] = I(h);
			answerOf(pFree, 1, a);
		}
	}
	/* any other class is `bad argument`, before a bad mode (step 4) */
	for (k = 0; k < 8; k++) {
		a[0] = textOfClass(refused[k], "a(b)");
		a[1] = I(0);
		a[2] = I(0);
		a[3] = ctx;
		a[4] = wordsNew(16);
		snprintf(what, sizeof what, "a %s pattern", fake_class_name(refused[k]));
		EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, what);
		a[1] = I(9);
		snprintf(what, sizeof what, "a %s pattern before mode 9", fake_class_name(refused[k]));
		EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, what);
	}
	/* compile's context: a WordArray exactly, before a bad mode */
	for (k = 0; k < 4; k++) {
		obj = wordsOfClass(wordArrayRefused[k], 8);
		W(obj)[0] = 5;	/* the valid words of context(5, 0, 1) */
		W(obj)[5] = 1;
		a[0] = bstr("a");
		a[1] = I(0);
		a[2] = I(0);
		a[3] = obj;
		a[4] = wordsNew(16);
		snprintf(what, sizeof what, "a %s as the context", fake_class_name(wordArrayRefused[k]));
		EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, what);
		a[1] = I(9);
		EXPECT_FAIL(pCompile, 5, a, PrimErrBadArgument, "a context of another class before mode 9");
	}

	/* scan's subject */
	h8 = compile(bstr("\\d"), 0, 0);
	h32 = compile(wstr("\\d"), 2, 0);
	buffer = wordsNew(12 + 32);
	for (k = 0; k < 3; k++) {
		CHECK(scan(h8, textOfClass(bytesOk[k], "a1b2"), 0, 0, limits, 16, buffer) == 0 && W(buffer)[0] == 2,
		      "a %s subject, 8-bit code", fake_class_name(bytesOk[k]));
		CHECK(scan(h32, textOfClass(bytesOk[k], "a1b2"), 0, 0, limits, 16, buffer) == 0 && W(buffer)[0] == 2,
		      "a %s subject, 32-bit code (widened)", fake_class_name(bytesOk[k]));
	}
	for (k = 0; k < 2; k++) {
		CHECK(scan(h32, textOfClass(wordsOk[k], "a1b2"), 0, 0, limits, 16, buffer) == 0 && W(buffer)[0] == 2,
		      "a %s subject, 32-bit code", fake_class_name(wordsOk[k]));
	}
	for (k = 0; k < 8; k++) {
		scanArgs(a, isWordsClass(refused[k]) ? h32 : h8,
		         textOfClass(refused[k], "a1b2"), 0, 0, limits, 16, buffer);
		snprintf(what, sizeof what, "a %s subject", fake_class_name(refused[k]));
		EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, what);
		a[2] = I(99);
		snprintf(what, sizeof what, "a %s subject before a bad start", fake_class_name(refused[k]));
		EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, what);
	}
	/* scan's limits: a WordArray exactly, before a bad start */
	for (k = 0; k < 4; k++) {
		obj = wordsOfClass(wordArrayRefused[k], 8);
		W(obj)[3] = 0xFFFFFFFFu;	/* the valid words of limitsNew(0xFFFFFFFF, 0) */
		scanArgs(a, h8, bstr("a1b2"), 0, 0, obj, 16, buffer);
		snprintf(what, sizeof what, "a %s as the scan limits", fake_class_name(wordArrayRefused[k]));
		EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, what);
		a[2] = I(99);
		EXPECT_FAIL(pScan, 7, a, PrimErrBadArgument, "scan limits of another class before a bad start");
	}

	/* substitute's subject and replacement */
	for (k = 0; k < 5; k++) {
		sqInt cls = k < 3 ? bytesOk[k] : wordsOk[k - 3];
		size_t r;

		for (r = 0; r < 5; r++) {
			sqInt rcls = r < 3 ? bytesOk[r] : wordsOk[r - 3];
			int wide = k >= 3 || r >= 3;

			dest = wide ? fake_new(fakeWideString, 16) : fake_new(fakeByteString, 16);
			state = wordsNew(12);
			substArgs(a, wide ? h32 : h8, textOfClass(cls, "a1b2"), textOfClass(rcls, "-"), S_GLOBAL, limits, dest,
			          state);
			CHECK(intAnswer(pSubst, 7, a) == 0 && W(state)[3] == 4, "a %s subject and a %s replacement",
			      fake_class_name(cls), fake_class_name(rcls));
		}
	}
	for (k = 0; k < 8; k++) {
		int words = isWordsClass(refused[k]);

		dest = words ? fake_new(fakeWideString, 16) : fake_new(fakeByteString, 16);
		state = wordsNew(12);
		substArgs(a, words ? h32 : h8, textOfClass(refused[k], "a1b2"), bstr("-"), S_GLOBAL, limits, dest, state);
		snprintf(what, sizeof what, "a %s subject to substitute", fake_class_name(refused[k]));
		EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, what);
		substArgs(a, words ? h32 : h8, bstr("a1b2"), textOfClass(refused[k], "-"), S_GLOBAL, limits, dest, state);
		snprintf(what, sizeof what, "a %s replacement", fake_class_name(refused[k]));
		EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, what);
		W(state)[9] = 2;	/* a bad state is step 4 */
		snprintf(what, sizeof what, "a %s replacement before a bad state", fake_class_name(refused[k]));
		EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, what);
	}
	/* substitute's limits: a WordArray exactly */
	for (k = 0; k < 4; k++) {
		obj = wordsOfClass(wordArrayRefused[k], 8);
		W(obj)[3] = 0xFFFFFFFFu;	/* the valid words of limitsNew(0xFFFFFFFF, 0) */
		substArgs(a, h8, bstr("a1b2"), bstr("-"), S_GLOBAL, obj, fake_new(fakeByteString, 16), wordsNew(12));
		snprintf(what, sizeof what, "a %s as the substitute limits", fake_class_name(wordArrayRefused[k]));
		EXPECT_FAIL(pSubst, 7, a, PrimErrBadArgument, what);
	}

	/* the bytes of the UTF-8 count and skip: a ByteArray exactly, before a
	   bad index */
	a[0] = barray("a\xc3\xa9");
	a[1] = I(0);
	a[2] = I(3);
	CHECK(intAnswer(pCount, 3, a) == 2, "count of a ByteArray");
	a[2] = I(1);
	CHECK(intAnswer(pSkip, 3, a) == 1, "skip in a ByteArray");
	for (k = 0; k < 4; k++) {
		a[0] = textOfClass(byteArrayRefused[k], "a\xc3\xa9");
		a[1] = I(0);
		a[2] = I(3);
		snprintf(what, sizeof what, "count of a %s", fake_class_name(byteArrayRefused[k]));
		EXPECT_FAIL(pCount, 3, a, PrimErrBadArgument, what);
		a[2] = I(1);
		snprintf(what, sizeof what, "skip in a %s", fake_class_name(byteArrayRefused[k]));
		EXPECT_FAIL(pSkip, 3, a, PrimErrBadArgument, what);
		a[1] = I(99);
		snprintf(what, sizeof what, "skip in a %s before a bad index", fake_class_name(byteArrayRefused[k]));
		EXPECT_FAIL(pSkip, 3, a, PrimErrBadArgument, what);
		a[2] = I(99);
		snprintf(what, sizeof what, "count of a %s before a bad index", fake_class_name(byteArrayRefused[k]));
		EXPECT_FAIL(pCount, 3, a, PrimErrBadArgument, what);
	}
	a[0] = I(h8);
	CHECK(answerOf(pFree, 1, a) == fakeTrueObject, "free h8");
	a[0] = I(h32);
	CHECK(answerOf(pFree, 1, a) == fakeTrueObject, "free h32");
}


/*** G9 random ***/

static sqInt
randomObject(int64_t h8, int64_t h32)
{
	switch (below(19)) {
	case 0: return I((sqInt)below(10) - 2);
	case 1: return I(h8);
	case 2: return I(h32);
	case 3: return bstr("a1b2");
	case 4: return wstr("a1b2");
	case 5: return barray("\xc3\xa9");
	case 6: return wordsNew(below(80));
	case 7: return fake_new(fakeByteString, below(40));
	case 8: return fake_array(fakeArray, NULL, 0);
	case 9: return fake_compiled_method(8);
	case 10: return fakeNil;
	case 11: return limitsNew(below(2) ? 0xFFFFFFFFu : 0, below(8));
	case 12: return I((sqInt)next() >> 4);
	case 13: return fake_character(below(300));
	case 14: return wordsOfClass(fakeWideSymbol, below(80));
	case 15: return fake_bytes(fakeByteSymbol, "a1b2a1b2a1b2a1b2", below(17));
	case 16: return wordsOfClass(fakeBitmap, below(80));
	case 17: return fake_boxed_float(1.0e300);	/* its own 2 words: a subject reads them */
	default: return fake_large((const uint8_t *)"\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c\x0d\x0e\x0f\x10", 16, 0);
	}
}

static void
checkRandom(long rounds)
{
	Primitive prims[] = { pCompile, pScan, pSubst, pFree, pNames, pMessage, pCount, pSkip, pBudgets };
	int nargs[] = { 5, 7, 7, 1, 2, 1, 3, 3, 2 };
	int64_t h8 = compile(bstr("(a)|b"), 0, 0), h32 = compile(wstr("(a)|b"), 2, 0);
	long r;

	section = "G9 random";
	for (r = 0; r < rounds; r++) {
		size_t mark = fake_mark();
		int k = (int)below(9), i;
		sqInt a[7];
		FakeAnswer f;
		Snap s;

		for (i = 0; i < nargs[k]; i++) {
			a[i] = randomObject(h8, h32);
			if (below(5) == 0) {
				fake_set_immutable(a[i] & 7 ? fakeNil : a[i], 1);
			}
		}
		/* the objects of the classes the image never passes as an output */
		{
			sqInt kept[7];
			int n = 0;

			for (i = 0; i < nargs[k]; i++) {
				if (fake_is_object(a[i]) && (fake_class_of(a[i]) == fakeWideSymbol || fake_class_of(a[i]) == fakeByteSymbol
				                             || fake_class_of(a[i]) == fakeBitmap || fake_class_of(a[i]) == fakeBoxedFloat
				                             || fake_class_of(a[i]) == fakeLargePositiveInteger)) {
					kept[n++] = a[i];
				}
			}
			snap(&s, n, kept);
		}
		f = call(prims[k], nargs[k], a);
		CHECK(unchanged(&s), "primitive %d wrote into a Symbol, a Bitmap, a BoxedFloat64 or a LargePositiveInteger", k);
		CHECK(f.returned || f.code == PrimErrBadArgument || f.code == PrimErrBadIndex || f.code == PrimErrNotFound
		      || f.code == PrimErrNoModification, "primitive %d: failure %lld", k, (long long)f.code);
		if (prims[k] == pCompile && f.returned && fake_is_int(f.value) && fake_int_value(f.value) >= ((sqInt)1 << 56)) {
			a[0] = f.value;
			call(pFree, 1, a);
		}
		fake_set_immutable(fakeNil, 0);
		if (prims[k] == pBudgets) {
			a[0] = a[1] = I(0);
			call(pBudgets, 2, a);
		}
		fake_release(mark);
	}
}


/*** G-callouts: scans with callouts, through the callback kit (Phase 2 SPEC 4.5) ***/

#ifndef PrimErrCallbackError
# define PrimErrCallbackError 20
#endif

static sqInt opClass;
static long calloutsSeen;
static sqInt calloutAnswer;
static sqInt lastRequest;

static sqInt
newOp(void)
{
	sqInt op = fake_new(opClass, 0);

	fake_set_slot(op, 0, I(0));
	fake_set_slot(op, 5, I(0));
	fake_set_slot(op, 7, I(0));
	fake_set_slot(op, 8, fake_new(fakeWideString, 0));
	return op;
}

/* CallbackKitOperation>>run: of a scan with callouts (a[7] is the op): each
   request answered with calloutAnswer, by the kit's resume (resume 1) or by
   the scan's resend */
static FakeAnswer
runScan(sqInt *a, int resume)
{
	sqInt op = a[7], r[2];
	FakeAnswer f;
	int first = 1;

	for (;;) {
		fake_allow_op(op);
		if (first || !resume) {
			f = fake_call(pScanCallouts, fakeNil, 8, a);
		} else {
			r[0] = op;
			r[1] = fake_slot(op, 6);
			f = fake_call(pResume, fakeNil, 2, r);
		}
		fake_allow_op(0);
		first = 0;
		CHECK(f.protocolErrors == 0, "callouts: protocol error: %s", fake_last_error());
		if (!f.returned || f.value != op) {
			return f;
		}
		calloutsSeen++;
		lastRequest = fake_slot(op, 4);
		fake_set_slot(op, 6, calloutAnswer);
		fake_set_slot(op, 7, fake_slot(op, 5));
	}
}

static void
checkCallouts(void)
{
	sqInt ctx = context(5, 0, 1), info = wordsNew(16), a[8], buffer, words;
	int64_t h, plain;
	FakeAnswer f;
	int resume;

	section = "G-callouts";
	opClass = fake_class("CallbackKitOperation", 1, 11);
	h = compileWith(bstr("\\w+(?C1)"), 0, 0, ctx, info);
	plain = compileWith(bstr("\\w+"), 0, 0, ctx, info);
	for (resume = 0; resume < 2; resume++) {
		buffer = wordsNew(12 + 16 * 2);
		scanArgs(a, h, bstr("ab cd"), 0, 0, limitsNew(0, 0), 16, buffer);
		a[7] = newOp();
		calloutsSeen = 0;
		calloutAnswer = I(0);
		f = runScan(a, resume);
		CHECK(f.returned && f.value == I(0) && W(buffer)[0] == 2 && W(buffer)[12] == 0 && W(buffer)[13] == 2
		      && W(buffer)[14] == 3 && W(buffer)[15] == 5 && calloutsSeen == 2,
		      "callouts (%s): two matches, two callouts (%ld)", resume ? "resumes" : "resends", calloutsSeen);
		CHECK(fake_class_of(lastRequest) == fakeArray && fake_size(lastRequest) == 11
		      && fake_slot(lastRequest, 0) == I(1) && fake_slot(lastRequest, 1) == fakeNil
		      && fake_slot(lastRequest, 2) == I(5) && fake_slot(lastRequest, 3) == I(3),
		      "callouts: the request {1. nil. 5. 3. ...}");
		CHECK(fake_int_value(fake_slot(a[7], 0)) == 0, "callouts: the op fresh again");
	}
	/* > 0 fails each match: none */
	buffer = wordsNew(12 + 16 * 2);
	scanArgs(a, h, bstr("ab cd"), 0, 0, limitsNew(0, 0), 16, buffer);
	a[7] = newOp();
	calloutAnswer = I(1);
	f = runScan(a, 1);
	CHECK(f.returned && f.value == I(0) && W(buffer)[0] == 0, "callouts: answer 1 fails every match");
	/* < 0 ends the scan with that code */
	buffer = wordsNew(12 + 16 * 2);
	scanArgs(a, h, bstr("ab cd"), 0, 0, limitsNew(0, 0), 16, buffer);
	a[7] = newOp();
	calloutAnswer = I(-37);
	f = runScan(a, 1);
	CHECK(f.returned && f.value == I(-37), "callouts: answer -37 ends the scan");
	/* a bad answer: PrimErrCallbackError, the op pending; its close ends it */
	buffer = wordsNew(12 + 16 * 2);
	scanArgs(a, h, bstr("ab cd"), 0, 0, limitsNew(0, 0), 16, buffer);
	a[7] = newOp();
	calloutAnswer = fakeNil;
	f = runScan(a, 1);
	CHECK(!f.returned && f.code == PrimErrCallbackError, "callouts: a nil answer fails PrimErrCallbackError (%lld)",
	      (long long)f.code);
	fake_allow_op(a[7]);
	f = fake_call(pClose, fakeNil, 1, &a[7]);
	fake_allow_op(0);
	CHECK(f.returned && f.value == I(0), "callouts: the close of the pending scan");
	/* a buffer made read-only while a callout waits: the resume refuses it */
	buffer = wordsNew(12 + 16 * 2);
	scanArgs(a, h, bstr("ab cd"), 0, 0, limitsNew(0, 0), 16, buffer);
	a[7] = newOp();
	fake_allow_op(a[7]);
	f = fake_call(pScanCallouts, fakeNil, 8, a);
	fake_allow_op(0);
	CHECK(f.returned && f.value == a[7], "callouts: pending");
	fake_set_immutable(buffer, 1);
	fake_set_slot(a[7], 6, I(0));
	fake_set_slot(a[7], 7, fake_slot(a[7], 5));
	{
		sqInt r[2] = { a[7], I(0) };

		fake_allow_op(a[7]);
		f = fake_call(pResume, fakeNil, 2, r);
		fake_allow_op(0);
		CHECK(!f.returned && f.code == PrimErrBadArgument, "callouts: a read-only buffer refused at the resume (%lld)",
		      (long long)f.code);
		fake_set_immutable(buffer, 0);
		fake_allow_op(a[7]);
		f = fake_call(pClose, fakeNil, 1, &a[7]);
		fake_allow_op(0);
		CHECK(f.returned, "callouts: closed");
	}
	/* an op with a code without callouts: today's answer at once */
	buffer = wordsNew(12 + 16 * 2);
	scanArgs(a, plain, bstr("ab cd"), 0, 0, limitsNew(0, 0), 16, buffer);
	a[7] = newOp();
	calloutsSeen = 0;
	f = runScan(a, 1);
	CHECK(f.returned && f.value == I(0) && W(buffer)[0] == 2 && calloutsSeen == 0, "callouts: none in the code");
	/* the eager scan (primitiveScan, 7 arguments) skips them; a nil op and
	   an eighth argument of the eager scan are refused (agy's review of
	   workflow 5, cbkit A2: the scan with callouts is a primitive of its own) */
	buffer = wordsNew(12 + 16 * 2);
	scanArgs(a, h, bstr("ab cd"), 0, 0, limitsNew(0, 0), 16, buffer);
	f = call(pScan, 7, a);
	CHECK(f.returned && f.value == I(0) && W(buffer)[0] == 2, "callouts: the eager scan skips them");
	a[7] = fakeNil;
	EXPECT_FAIL(pScanCallouts, 8, a, PrimErrBadArgument, "callouts: a nil op");
	a[7] = newOp();
	EXPECT_FAIL(pScan, 8, a, PrimErrBadNumArgs, "callouts: an op to the eager scan");
	/* enumerate */
	words = wordsNew(10);
	{
		sqInt e[2];
		int64_t h2 = compileWith(bstr("a(?C7)b(?C\"s\")"), 0, 0, ctx, info);

		e[0] = I(h2);
		e[1] = words;
		CHECK(intAnswer(pEnumerate, 2, e) == 2 && W(words)[0] == 7 && W(words)[1] == 0xFFFFFFFFu && W(words)[5] == 0,
		      "callouts: enumerate 7 and \"s\"");
		e[1] = wordsNew(0);
		CHECK(intAnswer(pEnumerate, 2, e) == 2, "callouts: enumerate counts past the words");
		fake_set_immutable(words, 1);
		e[1] = words;
		EXPECT_FAIL(pEnumerate, 2, e, PrimErrNoModification, "enumerate into a read-only WordArray");
	}
}

int
main(int argc, char **argv)
{
	struct VirtualMachine *vm = fake_init();
	long rounds = argc > 1 ? atol(argv[1]) : 20000;

	checkModule(vm);
	checkInfo();
	checkArity();
	checkCompile();
	checkScan();
	checkSubstitute();
	checkAliasing();
	checkSmall();
	checkClasses();
	checkInputClasses();
	checkCallouts();
	checkRandom(rounds);
	section = "G1 module";
	/* the class WideString, compared by identity once found by name, is
	   one GC root of the plugin until its shutdown (agy's review of
	   workflow 5, cbkit A2) */
	CHECK(fake_gc_roots() == 1, "the class WideString held as one GC root (%d)", fake_gc_roots());
	CHECK(shutdown() == 1, "shutdownModule");
	CHECK(fake_gc_roots() == 0, "no GC root after shutdownModule (%d)", fake_gc_roots());
#ifdef PC_TESTING
	CHECK(pc_test_tracker_live() == 0, "%zu bytes still tracked after shutdownModule", pc_test_tracker_live());
	CHECK(pc_test_reentrancy_check() == 0, "nested engine calls");
#endif
	fake_free_all();
	printf("gluetest: %ld checks, %ld failures\n", checks, failures);
	return failures ? 1 : 0;
}
