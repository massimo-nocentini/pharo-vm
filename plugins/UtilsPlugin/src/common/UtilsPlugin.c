/* UtilsPlugin.c -- the VM side of the UtilsPlugin: the module functions and
 * the primitives of the package VM-Plugins-Primitives (the submodule
 * plugins/UtilsPlugin/vm-plugins-primitives.st), which call the engine
 * (src/engine/upEngine.c) through upEngine.h.  The primitives, their names
 * and the order of their arguments are those of the UtilsPlugin of the
 * pharo-10 branch, whose image code they keep serving:
 *
 *   primitive_info              the protocol, the version, the platform
 *   primitive_fma               Float>>primitiveTimes:plus:
 *   primitive_strtok_r          String>>strtok:inclusive:
 *   primitive_decasteljau       UtilsPlugin class>>primDeCasteljau:into:at:
 *   primitive_randomknuth_init  UtilsPlugin class>>primKnuthState
 *   primitive_randomknuth_start KnuthRandom>>primStart
 *   primitive_randomknuth_next  KnuthRandom>>primNext:
 *
 * and those of Vigna's SplitMix64 (new in version 1.1, protocol 1):
 *
 *   primitive_splitmix64_next      SplitMix64>>primNext:
 *   primitive_splitmix64_nextfloat SplitMix64>>primNextFloat:
 *   primitive_splitmix64_fill      SplitMix64>>primOutputsOf:into:
 *
 * and that of the printing of SmallIntegers (new in version 1.2):
 *
 *   primitive_printinteger  SmallInteger>>primPrintBase:length:mode:
 *                           (VM-Plugins-Primitives-Overrides)
 *
 * and those of the printing of Floats and the reading of decimal numbers
 * (new in version 1.3):
 *
 *   primitive_printfloat    Float>>primPrintMode:
 *   primitive_parsenumber   ReadStream>>primNextNumberMode:maxExponent:
 *                           (VM-Plugins-Primitives-Overrides)
 *
 * and those of the lookups in method dictionaries (new in version 1.4):
 *
 *   primitive_canunderstand VMPrimitiveOverrides class>>
 *                           primCanUnderstand:in:dictionaryClass:
 *   primitive_implementors  VMPrimitiveOverrides class>>
 *                           primImplementorsOf:in:checking:named:dictionaryClass:
 *                           (VM-Plugins-Primitives-Overrides)
 *
 * docs/UtilsPlugin.md, section "Primitive contract", is the contract.
 *
 * Natively it is the shared library libUtilsPlugin.so, whose module
 * functions, primitives and primitive_xAccessorDepth variables the VM finds
 * with dlsym.  In the Emscripten VM it is a builtin plugin
 * (SQUEAK_BUILTIN_PLUGIN): every function is static and the VM finds them
 * through UtilsPlugin_exports, whose rows
 * cmake/emscripten/genPrimitiveTable.cmake parses line by line (keep the
 * layout: a tab, then {(void*)_m, "name\000\ddd", (void*)fn},).
 *
 * The primitives check all their arguments (the argument count, the kinds,
 * read-only, the sizes) before they write anything, and fail with a code
 * (PrimErrBadReceiver, PrimErrBadArgument, PrimErrBadNumArgs,
 * PrimErrNoModification, PrimErrNoMemory, PrimErrNoCMemory): the image then
 * runs its Smalltalk twin of the primitive (UtilsPluginSmalltalk), which
 * answers the same result or signals the error.  A forwarder is not of the
 * kind expected, so it fails too, and the accessor depths make the VM follow
 * the forwarders and retry once.
 *
 * Allocation: only instantiateClassindexableSize, which falls back to old
 * space when eden is full, plus the immediates (SmallIntegers, and the
 * SmallFloat64s of 64-bit VMs): the proxy's floatObjectOf allocates boxed
 * floats in eden only, and aborts the VM when eden is full.  Spur never
 * collects garbage inside an allocation of the proxy, so the oops and the
 * pointers to their bytes stay valid for the whole primitive.  Every pointer
 * store into an object goes through storePointerofObjectwithValue.  When an
 * allocation fails the VM has set PrimErrNoMemory, and retries the primitive
 * after a scavenge and after a full GC: primitive_decasteljau may then have
 * stored some of its points.
 */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"		/* The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions (EXPORT) */

#include "upEngine.h"

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

#define UP_PROTOCOL 1
#define UP_PLUGIN_VERSION "UtilsPlugin 1.4"

/* static in both modes: the VM itself defines a global interpreterProxy */
static struct VirtualMachine *interpreterProxy;
static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"UtilsPlugin (i)";
#else
	"UtilsPlugin (e)";
#endif

EXPORT(const char*) getModuleName(void);
EXPORT(sqInt) initialiseModule(void);
EXPORT(sqInt) primitive_canunderstand(void);
EXPORT(sqInt) primitive_decasteljau(void);
EXPORT(sqInt) primitive_fma(void);
EXPORT(sqInt) primitive_implementors(void);
EXPORT(sqInt) primitive_info(void);
EXPORT(sqInt) primitive_parsenumber(void);
EXPORT(sqInt) primitive_printfloat(void);
EXPORT(sqInt) primitive_printinteger(void);
EXPORT(sqInt) primitive_randomknuth_init(void);
EXPORT(sqInt) primitive_randomknuth_next(void);
EXPORT(sqInt) primitive_randomknuth_start(void);
EXPORT(sqInt) primitive_splitmix64_fill(void);
EXPORT(sqInt) primitive_splitmix64_next(void);
EXPORT(sqInt) primitive_splitmix64_nextfloat(void);
EXPORT(sqInt) primitive_strtok_r(void);
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter);
EXPORT(sqInt) shutdownModule(void);


/*** The module ***/

EXPORT(const char*)
getModuleName(void)
{
	return moduleName;
}

EXPORT(sqInt)
initialiseModule(void)
{
	return 1;
}

EXPORT(sqInt)
shutdownModule(void)
{
	return 1;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	interpreterProxy = anInterpreter;
	return interpreterProxy->majorVersion() == VM_PROXY_MAJOR
	    && interpreterProxy->minorVersion() >= VM_PROXY_MINOR;
}


/*** Objects ***/

static sqInt
fail(sqInt code)
{
	return interpreterProxy->primitiveFailFor(code);
}

/* An allocation, or 0 when it failed: the VM has set PrimErrNoMemory */
static sqInt
instantiate(sqInt aClass, sqInt size)
{
	sqInt oop = interpreterProxy->instantiateClassindexableSize(aClass, size);

	if (!oop && !interpreterProxy->failed()) {
		interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return oop;
}

static sqInt
byteString(const char *bytes, size_t length)
{
	sqInt oop = instantiate(interpreterProxy->classString(), (sqInt)length);

	if (oop && length) {
		memcpy(interpreterProxy->firstIndexableField(oop), bytes, length);
	}
	return oop;
}

/* Whether d is in the range of the SmallFloat64 immediates of 64-bit Spur
 * (as the VM's isSmallFloatValue: the exponents of 2^-127 .. 2^128, and
 * +0.0) */
static int
isSmallFloat(double d)
{
	uint64_t raw, exponent;

	if (sizeof(sqInt) != 8) {
		return 0;	/* 32-bit Spur has no immediate floats */
	}
	memcpy(&raw, &d, sizeof raw);
	exponent = (raw >> 52) & 0x7FF;
	return exponent > 896
		? exponent <= 0xFF + 896
		: (raw & ((1ULL << 52) - 1)) == 0 ? exponent == 0 : exponent == 896;
}

/* A Float of the value d, or 0 when the allocation failed */
static sqInt
newFloat(double d)
{
	sqInt oop;

	if (isSmallFloat(d)) {
		return interpreterProxy->floatObjectOf(d);	/* an immediate: no allocation */
	}
	/* classFloat() is BoxedFloat64: two 32-bit slots, in the platform's order */
	if ((oop = instantiate(interpreterProxy->classFloat(), 2))) {
		memcpy(interpreterProxy->firstIndexableField(oop), &d, sizeof d);
	}
	return oop;
}

/* The value of a Float or a SmallInteger as a double (as asFloat): 1, or 0
 * for anything else */
static int
numberValue(sqInt oop, double *value)
{
	if (interpreterProxy->isIntegerObject(oop)) {
		*value = (double)interpreterProxy->integerValueOf(oop);
		return 1;
	}
	if (interpreterProxy->isFloatObject(oop)) {
		*value = interpreterProxy->floatValueOf(oop);
		return 1;
	}
	return 0;
}

static int
isBooleanAt(int offset, int *value)
{
	sqInt oop = interpreterProxy->stackValue(offset);

	if (oop == interpreterProxy->trueObject()) {
		*value = 1;
		return 1;
	}
	if (oop == interpreterProxy->falseObject()) {
		*value = 0;
		return 1;
	}
	return 0;
}


/*** primitive_info ***/

/*	UtilsPlugin class>>primInfo
	<primitive: 'primitive_info' module: 'UtilsPlugin' error: ec>
	Answer { protocol. 'UtilsPlugin <version>'. platform } where platform is
	'native' or 'emscripten'. */
EXPORT(sqInt)
primitive_info(void)
{
	sqInt result, oop;
#ifdef __EMSCRIPTEN__
	static const char platform[] = "emscripten";
#else
	static const char platform[] = "native";
#endif

	if (interpreterProxy->methodArgumentCount() != 0) {
		return fail(PrimErrBadNumArgs);
	}
	if (!(result = instantiate(interpreterProxy->classArray(), 3))) {
		return 0;
	}
	interpreterProxy->storePointerofObjectwithValue(0, result, interpreterProxy->integerObjectOf(UP_PROTOCOL));
	if (!(oop = byteString(UP_PLUGIN_VERSION, strlen(UP_PLUGIN_VERSION)))) {
		return 0;
	}
	interpreterProxy->storePointerofObjectwithValue(1, result, oop);
	if (!(oop = byteString(platform, strlen(platform)))) {
		return 0;
	}
	interpreterProxy->storePointerofObjectwithValue(2, result, oop);
	return interpreterProxy->methodReturnValue(result);
}


/*** primitive_fma ***/

/*	Float>>primitiveTimes: y plus: z
	<primitive: 'primitive_fma' module: 'UtilsPlugin'>
	Answer self * y + z rounded once (C's fma).  Fail with #'bad receiver'
	unless the receiver is a Float, #'bad argument' unless y and z are
	Floats. */
EXPORT(sqInt)
primitive_fma(void)
{
	sqInt result;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return fail(PrimErrBadNumArgs);
	}
	if (!interpreterProxy->isFloatObject(interpreterProxy->stackValue(2))) {
		return fail(PrimErrBadReceiver);
	}
	if (!interpreterProxy->isFloatObject(interpreterProxy->stackValue(1))
	 || !interpreterProxy->isFloatObject(interpreterProxy->stackValue(0))) {
		return fail(PrimErrBadArgument);
	}
	result = newFloat(up_fma(
		interpreterProxy->floatValueOf(interpreterProxy->stackValue(2)),
		interpreterProxy->floatValueOf(interpreterProxy->stackValue(1)),
		interpreterProxy->floatValueOf(interpreterProxy->stackValue(0))));
	return result ? interpreterProxy->methodReturnValue(result) : 0;
}


/*** primitive_strtok_r ***/

/*	String>>strtok: delimiters inclusive: aBoolean
	<primitive: 'primitive_strtok_r' module: 'UtilsPlugin'>
	Answer an Array of new ByteStrings, the pieces of the receiver between
	the characters of delimiters: with aBoolean false the maximal runs of
	non-delimiters (strtok_r(3)), with aBoolean true every field between two
	delimiters, empty ones included, but an empty last one (the lines of a
	text, when the delimiters are its line ends).  Every byte counts, NUL
	too.  Fail with #'bad receiver' unless the receiver is a byte string,
	#'bad argument' unless delimiters is a byte string (or ByteArray) and
	aBoolean a Boolean. */
EXPORT(sqInt)
primitive_strtok_r(void)
{
	sqInt receiver, delimiters, result, piece;
	unsigned char set[256];
	up_splitter it;
	size_t start, length, count, index;
	int inclusive;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return fail(PrimErrBadNumArgs);
	}
	receiver = interpreterProxy->stackValue(2);
	delimiters = interpreterProxy->stackValue(1);
	if (interpreterProxy->isImmediate(receiver) || !interpreterProxy->isBytes(receiver)) {
		return fail(PrimErrBadReceiver);
	}
	if (interpreterProxy->isImmediate(delimiters) || !interpreterProxy->isBytes(delimiters)
	 || !isBooleanAt(0, &inclusive)) {
		return fail(PrimErrBadArgument);
	}
	up_byte_set(set, (const unsigned char *)interpreterProxy->firstIndexableField(delimiters),
		(size_t)interpreterProxy->byteSizeOf(delimiters));

	count = 0;
	up_split_init(&it, (const unsigned char *)interpreterProxy->firstIndexableField(receiver),
		(size_t)interpreterProxy->byteSizeOf(receiver), set, inclusive);
	while (up_split_next(&it, &start, &length)) {
		count++;
	}
	if (!(result = instantiate(interpreterProxy->classArray(), (sqInt)count))) {
		return 0;
	}
	index = 0;
	up_split_init(&it, (const unsigned char *)interpreterProxy->firstIndexableField(receiver),
		(size_t)interpreterProxy->byteSizeOf(receiver), set, inclusive);
	while (up_split_next(&it, &start, &length)) {
		if (!(piece = byteString((const char *)interpreterProxy->firstIndexableField(receiver) + start, length))) {
			return 0;
		}
		interpreterProxy->storePointerofObjectwithValue((sqInt)index++, result, piece);
	}
	return interpreterProxy->methodReturnValue(result);
}


/*** primitive_decasteljau ***/

/*	UtilsPlugin class>>primDeCasteljau: controlPoints into: curvePoints at: parameters
	<primitive: 'primitive_decasteljau' module: 'UtilsPlugin'>
	Store at curvePoints[j] a new Point, of Floats, the point at
	parameters[j] of the Bezier curve of controlPoints (up_bezier), for j in
	1 .. parameters size, and answer the receiver.  controlPoints is a
	non-empty Array of Points whose coordinates are Floats or SmallIntegers,
	parameters an Array of Floats or SmallIntegers, curvePoints a writable
	Array at least as large as parameters (controlPoints itself may be
	curvePoints: the control points are all read first).  Fail with
	#'bad argument' for anything else, #'no modification' when curvePoints is
	read-only, #'insufficient C memory' when the copy of the control points
	could not be allocated. */
EXPORT(sqInt)
primitive_decasteljau(void)
{
	sqInt controlPoints, curvePoints, parameters, point, oop;
	sqInt n, count, k, j;
	double *xs, t, qx, qy;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return fail(PrimErrBadNumArgs);
	}
	controlPoints = interpreterProxy->stackValue(2);
	curvePoints = interpreterProxy->stackValue(1);
	parameters = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isArray(controlPoints) || !interpreterProxy->isArray(curvePoints)
	 || !interpreterProxy->isArray(parameters)) {
		return fail(PrimErrBadArgument);
	}
	n = interpreterProxy->stSizeOf(controlPoints);
	count = interpreterProxy->stSizeOf(parameters);
	if (n < 1 || interpreterProxy->stSizeOf(curvePoints) < count) {
		return fail(PrimErrBadArgument);
	}
	for (k = 0; k < n; k++) {
		point = interpreterProxy->fetchPointerofObject(k, controlPoints);
		if (interpreterProxy->isImmediate(point)
		 || !interpreterProxy->isKindOfClass(point, interpreterProxy->classPoint())
		 || interpreterProxy->slotSizeOf(point) < 2
		 || !numberValue(interpreterProxy->fetchPointerofObject(0, point), &t)
		 || !numberValue(interpreterProxy->fetchPointerofObject(1, point), &t)) {
			return fail(PrimErrBadArgument);
		}
	}
	for (j = 0; j < count; j++) {
		if (!numberValue(interpreterProxy->fetchPointerofObject(j, parameters), &t)) {
			return fail(PrimErrBadArgument);
		}
	}
	if (interpreterProxy->isOopImmutable(curvePoints)) {
		return fail(PrimErrNoModification);
	}
	if (!(xs = malloc(2 * (size_t)n * sizeof(double)))) {
		return fail(PrimErrNoCMemory);
	}
	for (k = 0; k < n; k++) {
		point = interpreterProxy->fetchPointerofObject(k, controlPoints);
		numberValue(interpreterProxy->fetchPointerofObject(0, point), &xs[k]);
		numberValue(interpreterProxy->fetchPointerofObject(1, point), &xs[n + k]);
	}
	for (j = 0; j < count; j++) {
		numberValue(interpreterProxy->fetchPointerofObject(j, parameters), &t);
		up_bezier(xs, xs + n, (size_t)n, t, &qx, &qy);
		if (!(point = instantiate(interpreterProxy->classPoint(), 0))) {
			free(xs);
			return 0;
		}
		if (!(oop = newFloat(qx))) {
			free(xs);
			return 0;
		}
		interpreterProxy->storePointerofObjectwithValue(0, point, oop);
		if (!(oop = newFloat(qy))) {
			free(xs);
			return 0;
		}
		interpreterProxy->storePointerofObjectwithValue(1, point, oop);
		interpreterProxy->storePointerofObjectwithValue(j, curvePoints, point);
	}
	free(xs);
	return interpreterProxy->methodReturnReceiver();
}


/*** Knuth's generator: primitive_randomknuth_* ***/

/* The state of a generator: { ByteArray of KK doubles (Knuth's ran_u).
 * ByteArray of QUALITY doubles (ranf_arr_buf). cursor }, where cursor is
 * the 1-based index of the next fraction of the buffer, at most KK + 1 (the
 * index of its -1, which starts a new cycle) */
#define STATE_SLOTS 3

static int
isWritableBytes(sqInt oop, sqInt size)
{
	return !interpreterProxy->isImmediate(oop)
		&& interpreterProxy->isBytes(oop)
		&& interpreterProxy->byteSizeOf(oop) == size
		&& !interpreterProxy->isOopImmutable(oop);
}

/* Whether state is a generator's state that the primitives may update: 1,
 * or 0 (and the failure code is set) */
static int
checkState(sqInt state)
{
	sqInt cursor;

	if (!interpreterProxy->isArray(state) || interpreterProxy->stSizeOf(state) != STATE_SLOTS
	 || !isWritableBytes(interpreterProxy->fetchPointerofObject(0, state), UP_KNUTH_STATE_BYTES)
	 || !isWritableBytes(interpreterProxy->fetchPointerofObject(1, state), UP_KNUTH_BUFFER_BYTES)) {
		fail(PrimErrBadArgument);
		return 0;
	}
	cursor = interpreterProxy->fetchPointerofObject(2, state);
	if (!interpreterProxy->isIntegerObject(cursor)
	 || interpreterProxy->integerValueOf(cursor) < 1
	 || interpreterProxy->integerValueOf(cursor) > UP_KNUTH_KK + 1) {
		fail(PrimErrBadArgument);
		return 0;
	}
	if (interpreterProxy->isOopImmutable(state)) {
		fail(PrimErrNoModification);
		return 0;
	}
	return 1;
}

static double *
stateArray(sqInt state, sqInt index)
{
	return (double *)interpreterProxy->firstIndexableField(interpreterProxy->fetchPointerofObject(index, state));
}

/* Seed the state (ranf_start), with an empty buffer: the next fraction
 * starts a new cycle */
static void
startState(sqInt state, int64_t seed)
{
	up_knuth_start(seed, stateArray(state, 0));
	stateArray(state, 1)[0] = -1;
	interpreterProxy->storePointerofObjectwithValue(2, state, interpreterProxy->integerObjectOf(1));
}

/*	UtilsPlugin class>>primKnuthState
	<primitive: 'primitive_randomknuth_init' module: 'UtilsPlugin'>
	Answer a new state, seeded with 314159 (the seed of Knuth's ranf_arr_cycle
	when it was never seeded). */
EXPORT(sqInt)
primitive_randomknuth_init(void)
{
	sqInt state, oop;

	if (interpreterProxy->methodArgumentCount() != 0) {
		return fail(PrimErrBadNumArgs);
	}
	if (!(state = instantiate(interpreterProxy->classArray(), STATE_SLOTS))) {
		return 0;
	}
	if (!(oop = instantiate(interpreterProxy->classByteArray(), UP_KNUTH_STATE_BYTES))) {
		return 0;
	}
	interpreterProxy->storePointerofObjectwithValue(0, state, oop);
	if (!(oop = instantiate(interpreterProxy->classByteArray(), UP_KNUTH_BUFFER_BYTES))) {
		return 0;
	}
	interpreterProxy->storePointerofObjectwithValue(1, state, oop);
	startState(state, 314159);
	return interpreterProxy->methodReturnValue(state);
}

/*	KnuthRandom>>primStart
	<primitive: 'primitive_randomknuth_start' module: 'UtilsPlugin'>
	Seed the state, the first slot of the receiver, with the SmallInteger of
	its second slot (its low 30 bits, as Knuth's ranf_start), and answer the
	receiver.  Fail with #'bad receiver' unless the receiver has these two
	slots, #'bad argument' unless the state is one, #'no modification' when
	it is read-only. */
EXPORT(sqInt)
primitive_randomknuth_start(void)
{
	sqInt receiver, state, seed;

	if (interpreterProxy->methodArgumentCount() != 0) {
		return fail(PrimErrBadNumArgs);
	}
	receiver = interpreterProxy->stackValue(0);
	if (interpreterProxy->isImmediate(receiver) || !interpreterProxy->isPointers(receiver)
	 || interpreterProxy->slotSizeOf(receiver) < 2
	 || !interpreterProxy->isIntegerObject(seed = interpreterProxy->fetchPointerofObject(1, receiver))) {
		return fail(PrimErrBadReceiver);
	}
	state = interpreterProxy->fetchPointerofObject(0, receiver);
	if (!checkState(state)) {
		return 0;
	}
	startState(state, (int64_t)interpreterProxy->integerValueOf(seed));
	return interpreterProxy->methodReturnReceiver();
}

/*	KnuthRandom>>primNext: state
	<primitive: 'primitive_randomknuth_next' module: 'UtilsPlugin'>
	Answer the next fraction of the state, a Float in [0, 1) (Knuth's
	ranf_arr_next), and advance it.  Fail with #'bad argument' unless state
	is one, #'no modification' when it is read-only. */
EXPORT(sqInt)
primitive_randomknuth_next(void)
{
	sqInt state, cursor, result;
	double *buffer, r;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return fail(PrimErrBadNumArgs);
	}
	state = interpreterProxy->stackValue(0);
	if (!checkState(state)) {
		return 0;
	}
	buffer = stateArray(state, 1);
	cursor = interpreterProxy->integerValueOf(interpreterProxy->fetchPointerofObject(2, state));
	if (buffer[cursor - 1] < 0) {
		/* a new cycle, whose first fraction is next: the state stays
		 * consistent if the Float below cannot be allocated, and the VM's
		 * retry answers that fraction */
		up_knuth_cycle(stateArray(state, 0), buffer);
		cursor = 1;
		interpreterProxy->storePointerofObjectwithValue(2, state, interpreterProxy->integerObjectOf(cursor));
	}
	r = buffer[cursor - 1];
	/* a fraction in [0, 1): a SmallFloat64 on 64-bit VMs, but tiny ones */
	if (!(result = newFloat(r))) {
		return 0;
	}
	interpreterProxy->storePointerofObjectwithValue(2, state, interpreterProxy->integerObjectOf(cursor + 1));
	return interpreterProxy->methodReturnValue(result);
}


/*** Vigna's SplitMix64: primitive_splitmix64_* ***/

/* Whether oop is a non-empty indexable object of 64-bit elements (a
 * DoubleWordArray), of count elements (any count when count < 0), and
 * writable: 1, or 0 (and the failure code is set).  The proxy has no test of
 * the format: these are the bits objects that are neither bytes nor 32-bit
 * words, with 8 bytes per element (16-bit ones have 2; empty ones, which
 * have none, are refused) */
static int
checkWords64(sqInt oop, sqInt count)
{
	sqInt size;

	if (!interpreterProxy->isWordsOrBytes(oop) || interpreterProxy->isBytes(oop)
	 || interpreterProxy->isWords(oop)) {
		fail(PrimErrBadArgument);
		return 0;
	}
	size = interpreterProxy->stSizeOf(oop);
	if (size < 1 || interpreterProxy->byteSizeOf(oop) != 8 * size || (count >= 0 && size != count)) {
		fail(PrimErrBadArgument);
		return 0;
	}
	if (interpreterProxy->isOopImmutable(oop)) {
		fail(PrimErrNoModification);
		return 0;
	}
	return 1;
}

static uint64_t *
words64(sqInt oop)
{
	return (uint64_t *)interpreterProxy->firstIndexableField(oop);
}

/* The Integer of value: a SmallInteger, or a new LargePositiveInteger
 * (normalized: no leading zero byte), or 0 when the allocation failed.  Not
 * the proxy's positive64BitIntegerFor, which allocates in eden only, and
 * aborts the VM when eden is full */
static sqInt
positiveInteger64(uint64_t value)
{
	sqInt oop;
	unsigned char *bytes;
	size_t count, i;

	if (value <= (uint64_t)(((usqInt)-1) >> 1) && interpreterProxy->isIntegerValue((sqInt)value)) {
		return interpreterProxy->integerObjectOf((sqInt)value);
	}
	count = 8;
	while (count > 1 && (value >> (8 * (count - 1))) == 0) {
		count--;
	}
	if ((oop = instantiate(interpreterProxy->classLargePositiveInteger(), (sqInt)count))) {
		bytes = (unsigned char *)interpreterProxy->firstIndexableField(oop);
		for (i = 0; i < count; i++) {
			bytes[i] = (unsigned char)(value >> (8 * i));	/* the least significant first */
		}
	}
	return oop;
}

/*	SplitMix64>>primNext: state
	<primitive: 'primitive_splitmix64_next' module: 'UtilsPlugin'>
	Answer the next output of state, an Integer in [0, 2^64) (Vigna's
	next()), and advance it.  state is a writable DoubleWordArray of 1, the
	64-bit state x.  Fail with #'bad argument' unless state is one, #'no
	modification' when it is read-only. */
EXPORT(sqInt)
primitive_splitmix64_next(void)
{
	sqInt state, result;
	uint64_t x, z;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return fail(PrimErrBadNumArgs);
	}
	state = interpreterProxy->stackValue(0);
	if (!checkWords64(state, 1)) {
		return 0;
	}
	x = words64(state)[0];
	z = up_splitmix64_next(&x);
	/* the state advances only with an answer: after a failed allocation,
	 * the VM's retry answers the same output */
	if (!(result = positiveInteger64(z))) {
		return 0;
	}
	words64(state)[0] = x;
	return interpreterProxy->methodReturnValue(result);
}

/*	SplitMix64>>primNextFloat: state
	<primitive: 'primitive_splitmix64_nextfloat' module: 'UtilsPlugin'>
	Answer the fraction of the next output of state, a Float in [0, 1) (its
	top 53 bits times 2^-53), and advance it.  Fails as
	primitive_splitmix64_next. */
EXPORT(sqInt)
primitive_splitmix64_nextfloat(void)
{
	sqInt state, result;
	uint64_t x;
	double r;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return fail(PrimErrBadNumArgs);
	}
	state = interpreterProxy->stackValue(0);
	if (!checkWords64(state, 1)) {
		return 0;
	}
	x = words64(state)[0];
	r = up_splitmix64_fraction(up_splitmix64_next(&x));
	/* a multiple of 2^-53: a SmallFloat64 on 64-bit VMs */
	if (!(result = newFloat(r))) {
		return 0;
	}
	words64(state)[0] = x;
	return interpreterProxy->methodReturnValue(result);
}

/*	SplitMix64>>primOutputsOf: state into: aDoubleWordArray
	<primitive: 'primitive_splitmix64_fill' module: 'UtilsPlugin'>
	Store the next outputs of state in the elements of aDoubleWordArray, in
	order, advance state as many times, and answer aDoubleWordArray.  Both
	are writable DoubleWordArrays, state of 1 element and aDoubleWordArray
	of at least 1, and they are two objects.  Fail with #'bad argument'
	otherwise, #'no modification' when one is read-only. */
EXPORT(sqInt)
primitive_splitmix64_fill(void)
{
	sqInt state, array;
	uint64_t x;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return fail(PrimErrBadNumArgs);
	}
	state = interpreterProxy->stackValue(1);
	array = interpreterProxy->stackValue(0);
	if (!checkWords64(state, 1) || !checkWords64(array, -1)) {
		return 0;
	}
	if (array == state) {
		return fail(PrimErrBadArgument);
	}
	x = words64(state)[0];
	up_splitmix64_fill(&x, words64(array), (size_t)interpreterProxy->stSizeOf(array));
	words64(state)[0] = x;
	return interpreterProxy->methodReturnValue(array);
}


/*** primitive_printinteger ***/

/*	SmallInteger>>primPrintBase: base length: length mode: mode
	<primitive: 'primitive_printinteger' module: 'UtilsPlugin'>
	Answer a new ByteString of the receiver in base (2 .. 36) as Pharo's
	SmallInteger printing writes it: mode 0, at least length characters,
	spaces before the sign (printOn:base:length:padded: false); mode 1, at
	least length characters, zeros after the sign (padded: true); mode 2,
	exactly length digits, zeros first (printStringBase:nDigits:, which
	assumes 0 <= self < base ** length).  Fail with #'bad receiver' unless
	the receiver is a SmallInteger, #'bad argument' unless base, length (0
	.. 2^24) and mode are SmallIntegers of these ranges, or for mode 2 with
	a negative receiver or one of more than length digits. */
EXPORT(sqInt)
primitive_printinteger(void)
{
	sqInt receiver, baseOop, lengthOop, modeOop, result;
	sqInt base, length, mode;
	size_t size;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return fail(PrimErrBadNumArgs);
	}
	receiver = interpreterProxy->stackValue(3);
	baseOop = interpreterProxy->stackValue(2);
	lengthOop = interpreterProxy->stackValue(1);
	modeOop = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isIntegerObject(receiver)) {
		return fail(PrimErrBadReceiver);
	}
	if (!interpreterProxy->isIntegerObject(baseOop)
	 || !interpreterProxy->isIntegerObject(lengthOop)
	 || !interpreterProxy->isIntegerObject(modeOop)) {
		return fail(PrimErrBadArgument);
	}
	base = interpreterProxy->integerValueOf(baseOop);
	length = interpreterProxy->integerValueOf(lengthOop);
	mode = interpreterProxy->integerValueOf(modeOop);
	if (base < 2 || base > 36 || length < 0 || length > (1 << 24) || mode < 0 || mode > 2) {
		return fail(PrimErrBadArgument);
	}
	size = up_print_integer_size((int64_t)interpreterProxy->integerValueOf(receiver), (unsigned)base, (size_t)length, (int)mode);
	if (!size) {
		return fail(PrimErrBadArgument);
	}
	if (!(result = instantiate(interpreterProxy->classString(), (sqInt)size))) {
		return 0;
	}
	up_print_integer((int64_t)interpreterProxy->integerValueOf(receiver), (unsigned)base, (size_t)length, (int)mode,
		(char *)interpreterProxy->firstIndexableField(result));
	return interpreterProxy->methodReturnValue(result);
}


/*** primitive_printfloat ***/

/*	Float>>primPrintMode: mode
	<primitive: 'primitive_printfloat' module: 'UtilsPlugin'>
	Answer a new ByteString of the receiver in base 10 as Pharo prints it
	with its exact policy (up_print_float): mode 0, as
	absPrintExactlyOn:base: 10, for a receiver > 0; mode 1, as
	printOn:base: 10, with the sign, '0.0' and '-0.0'.  Fail with
	#'bad receiver' unless the receiver is a Float, #'bad argument' unless
	mode is 0 or 1, and for an infinity or a NaN, or in mode 0 a receiver
	that is not > 0 (Pharo's code prints those). */
EXPORT(sqInt)
primitive_printfloat(void)
{
	char out[UP_PRINT_FLOAT_MAX];
	sqInt receiver, modeOop, mode, result;
	size_t size;

	if (interpreterProxy->methodArgumentCount() != 1) {
		return fail(PrimErrBadNumArgs);
	}
	receiver = interpreterProxy->stackValue(1);
	modeOop = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isFloatObject(receiver)) {
		return fail(PrimErrBadReceiver);
	}
	if (!interpreterProxy->isIntegerObject(modeOop)
	 || (mode = interpreterProxy->integerValueOf(modeOop)) < 0 || mode > 1) {
		return fail(PrimErrBadArgument);
	}
	if (!(size = up_print_float(interpreterProxy->floatValueOf(receiver), (int)mode, out))) {
		return fail(PrimErrBadArgument);
	}
	if (!(result = byteString(out, size))) {
		return 0;
	}
	return interpreterProxy->methodReturnValue(result);
}


/*** primitive_parsenumber ***/

/*	ReadStream>>primNextNumberMode: mode maxExponent: maxExponent
	<primitive: 'primitive_parsenumber' module: 'UtilsPlugin'>
	Read the number at the receiver's position as NumberParser reads it,
	when it is one that the engine answers exactly (up_parse_number): mode
	0 as nextNumber (maxExponent its setting), mode 1 as nextIntegerBase:
	10.  Answer it, a SmallInteger or a Float, and set the receiver's
	position after its last character.  Fail with #'bad receiver' unless the
	receiver has the slots of a ReadStream (collection, position,
	readLimit), its collection a ByteString, 0 <= position <= readLimit <=
	the collection's size, and is not read-only; with #'bad argument'
	unless mode is 0 or 1 and maxExponent a SmallInteger; and with
	#'inappropriate operation' for any other characters, which Pharo's
	NumberParser reads then.  The receiver changes only when the primitive
	answers. */
EXPORT(sqInt)
primitive_parsenumber(void)
{
	sqInt receiver, collection, positionOop, limitOop, modeOop, maxOop, number;
	sqInt position, limit, mode, size;
	up_number parsed;
	int64_t integerMax = sizeof(sqInt) == 8 ? ((int64_t)1 << 60) - 1 : ((int64_t)1 << 30) - 1;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return fail(PrimErrBadNumArgs);
	}
	receiver = interpreterProxy->stackValue(2);
	modeOop = interpreterProxy->stackValue(1);
	maxOop = interpreterProxy->stackValue(0);
	if (interpreterProxy->isImmediate(receiver) || !interpreterProxy->isPointers(receiver)
	 || interpreterProxy->slotSizeOf(receiver) < 3 || interpreterProxy->isOopImmutable(receiver)) {
		return fail(PrimErrBadReceiver);
	}
	collection = interpreterProxy->fetchPointerofObject(0, receiver);
	positionOop = interpreterProxy->fetchPointerofObject(1, receiver);
	limitOop = interpreterProxy->fetchPointerofObject(2, receiver);
	if (interpreterProxy->isImmediate(collection)
	 || interpreterProxy->fetchClassOf(collection) != interpreterProxy->classString()
	 || !interpreterProxy->isIntegerObject(positionOop) || !interpreterProxy->isIntegerObject(limitOop)) {
		return fail(PrimErrBadReceiver);
	}
	position = interpreterProxy->integerValueOf(positionOop);
	limit = interpreterProxy->integerValueOf(limitOop);
	size = interpreterProxy->byteSizeOf(collection);
	if (position < 0 || position > limit || limit > size) {
		return fail(PrimErrBadReceiver);
	}
	if (!interpreterProxy->isIntegerObject(modeOop) || !interpreterProxy->isIntegerObject(maxOop)
	 || (mode = interpreterProxy->integerValueOf(modeOop)) < 0 || mode > 1) {
		return fail(PrimErrBadArgument);
	}
	if (!up_parse_number((const unsigned char *)interpreterProxy->firstIndexableField(collection),
			(size_t)position, (size_t)limit, mode == 0 ? UP_PARSE_NUMBER : UP_PARSE_INTEGER,
			(int64_t)interpreterProxy->integerValueOf(maxOop), integerMax, &parsed)) {
		return fail(PrimErrInappropriate);
	}
	if (parsed.kind == UP_NUMBER_INTEGER) {
		number = interpreterProxy->integerObjectOf((sqInt)parsed.integer);
	} else if (!(number = newFloat(parsed.real))) {
		return 0;	/* no memory: the receiver is unchanged */
	}
	interpreterProxy->storePointerofObjectwithValue(1, receiver, interpreterProxy->integerObjectOf((sqInt)parsed.end));
	return interpreterProxy->methodReturnValue(number);
}


/*** primitive_canunderstand and primitive_implementors ***/

/* Behavior>>canUnderstand: and the selection of
 * SystemNavigation>>allImplementorsOf:, read from the method dictionaries
 * (VM-Plugins-Primitives-Overrides; docs/UtilsPlugin.md, "Method lookup").
 *
 * A dictionary is probed as Pharo's code probes it: a nil methodDict is an
 * empty one (Behavior>>methodDict); MethodDictionary>>scanFor: probes the
 * keys (the indexable slots) from (hash \\ array size) + 1 to the end, then
 * from 1, and stops at the selector or at a nil key; the selector is there
 * when the value at that index of the array is not nil
 * (Dictionary>>includesKey:, MethodDictionary>>at:ifPresent:).  The hash is
 * the identity hash in the selector's header, which the VM's own lookup
 * reads (lookupMethodInDictionary:).
 *
 * The primitives answer nil when Pharo's code must answer: an immediate
 * selector, or one whose hash is not assigned yet (0: basicIdentityHash
 * would assign one); a dictionary that is not of the class dictionaryClass;
 * an array that is not an Array, or is empty; fewer keys than the array
 * has (basicAt: would fail); a full table without the selector (scanFor:
 * answers 0, and Pharo's code fails); a forwarder met as a behavior, a
 * dictionary, a key or a value (the VM's lookup and basicAt: follow it, a
 * plugin cannot); a chain of superclasses deeper than UP_LOOKUP_MAX_DEPTH.
 * The superclasses are read by superclassOf, which follows forwarders.
 * They fail only on arguments of the wrong kind. */

#define UP_LOOKUP_UNKNOWN (-1)
#define UP_LOOKUP_MAX_DEPTH 1024

static int
isForwarder(sqInt oop, sqInt nilObj)
{
	return !interpreterProxy->isImmediate(oop) && interpreterProxy->fetchClassOf(oop) == nilObj;
}

/* The identity hash of selector, or 0 when it has none or is immediate */
static uint32_t
selectorHash(sqInt selector, sqInt nilObj)
{
	if (interpreterProxy->isImmediate(selector) || isForwarder(selector, nilObj)) {
		return 0;
	}
	/* bits 0 to 21 of the second 32-bit word of the header (Spur) */
	return ((uint32_t *)(uintptr_t)selector)[1] & 0x3FFFFF;
}

/* Whether dict has selector: 1 (*valuePtr: the value), 0 or
 * UP_LOOKUP_UNKNOWN.  sizeRule 1: the size of the array must be a power of
 * two, for which the VM's lookup probes in this order too. */
static int
lookupInDictionary(sqInt dict, sqInt selector, uint32_t hash, sqInt dictClass, sqInt nilObj,
	int sizeRule, sqInt *valuePtr)
{
	sqInt array, key, value;
	sqInt finish, start, index;

	if (dict == nilObj) {
		return 0;
	}
	if (interpreterProxy->isImmediate(dict) || interpreterProxy->fetchClassOf(dict) != dictClass) {
		return UP_LOOKUP_UNKNOWN;
	}
	array = interpreterProxy->fetchPointerofObject(1, dict);
	if (interpreterProxy->isImmediate(array) || interpreterProxy->fetchClassOf(array) != interpreterProxy->classArray()) {
		return UP_LOOKUP_UNKNOWN;
	}
	finish = interpreterProxy->slotSizeOf(array);
	if (finish <= 0 || interpreterProxy->slotSizeOf(dict) - 2 < finish
	 || (sizeRule && (finish & (finish - 1)) != 0)) {
		return UP_LOOKUP_UNKNOWN;
	}
	start = (sqInt)(hash % (uint32_t)finish);
	index = start;
	do {
		key = interpreterProxy->fetchPointerofObject(2 + index, dict);
		if (key == nilObj || key == selector) {
			value = interpreterProxy->fetchPointerofObject(index, array);
			if (value == nilObj) {
				return 0;
			}
			if (isForwarder(value, nilObj)) {
				return UP_LOOKUP_UNKNOWN;
			}
			*valuePtr = value;
			return 1;
		}
		if (isForwarder(key, nilObj)) {
			return UP_LOOKUP_UNKNOWN;
		}
		if (++index == finish) {
			index = 0;
		}
	} while (index != start);
	return UP_LOOKUP_UNKNOWN;
}

/* A pointers object of at least 3 slots (superclass, methodDict, format) */
static int
isBehaviorShaped(sqInt behavior, sqInt nilObj)
{
	return !interpreterProxy->isImmediate(behavior) && !isForwarder(behavior, nilObj)
	    && interpreterProxy->isPointers(behavior) && interpreterProxy->slotSizeOf(behavior) >= 3;
}

/* VMPrimitiveOverrides class>>primCanUnderstand: selector in: aBehavior
 * dictionaryClass: MethodDictionary: true or false, as Pharo's
 * Behavior>>canUnderstand: answers (aBehavior or a superclass has selector
 * in its method dictionary), or nil */
EXPORT(sqInt)
primitive_canunderstand(void)
{
	sqInt selector, behavior, dictClass, nilObj, value, depth;
	uint32_t hash;
	int found;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return fail(PrimErrBadNumArgs);
	}
	selector = interpreterProxy->stackValue(2);
	behavior = interpreterProxy->stackValue(1);
	dictClass = interpreterProxy->stackValue(0);
	if (interpreterProxy->isImmediate(dictClass)) {
		return fail(PrimErrBadArgument);
	}
	nilObj = interpreterProxy->nilObject();
	found = UP_LOOKUP_UNKNOWN;
	if ((hash = selectorHash(selector, nilObj)) != 0) {
		found = 0;
		for (depth = 0; found == 0 && behavior != nilObj; depth++) {
			if (!isBehaviorShaped(behavior, nilObj) || depth >= UP_LOOKUP_MAX_DEPTH) {
				found = UP_LOOKUP_UNKNOWN;
				break;
			}
			found = lookupInDictionary(interpreterProxy->fetchPointerofObject(1, behavior),
				selector, hash, dictClass, nilObj, 0, &value);
			behavior = interpreterProxy->superclassOf(behavior);
		}
	}
	return interpreterProxy->methodReturnValue(found == UP_LOOKUP_UNKNOWN ? nilObj
		: found ? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}

/* The classes whose lookup of the checked selector reached the method, a
 * set of oops (open addressing, no deletion): no object moves during a
 * primitive. */
static sqInt *
classSetSlot(sqInt *table, size_t mask, sqInt oop)
{
	size_t index = (size_t)(((uint64_t)oop >> 3) * 0x9E3779B97F4A7C15ULL >> 20);

	for (index &= mask; table[index] && table[index] != oop; index = (index + 1) & mask) {
	}
	return &table[index];
}

/* VMPrimitiveOverrides class>>primImplementorsOf: selector in: behaviors
 * checking: method named: checkSelector dictionaryClass: MethodDictionary:
 * a new Array of the elements of the Array behaviors whose method dictionary
 * has selector, in their order, as [ :class | class includesSelector:
 * selector ] selects them with Behavior>>#includesSelector:; or nil.  It
 * answers so only when every element is a behavior whose class looks
 * checkSelector (#includesSelector:) up to method (that CompiledMethod of
 * Behavior), as the VM's lookup does: from the class, through the
 * superclasses, in dictionaries of the class dictionaryClass whose sizes are
 * powers of two; a nil methodDict on the way (the VM would send
 * cannotInterpret:), a selector found nowhere or another method make it
 * answer nil. */
EXPORT(sqInt)
primitive_implementors(void)
{
	sqInt selector, behaviors, method, checkSelector, dictClass, nilObj, result;
	sqInt count, size, index, behavior, klass, dict, value, *table, *slot;
	sqInt path[UP_LOOKUP_MAX_DEPTH];
	uint32_t hash, checkHash;
	size_t mask, depth, step;
	int found, answer;
	unsigned char *included;

	if (interpreterProxy->methodArgumentCount() != 5) {
		return fail(PrimErrBadNumArgs);
	}
	selector = interpreterProxy->stackValue(4);
	behaviors = interpreterProxy->stackValue(3);
	method = interpreterProxy->stackValue(2);
	checkSelector = interpreterProxy->stackValue(1);
	dictClass = interpreterProxy->stackValue(0);
	if (interpreterProxy->isImmediate(behaviors) || interpreterProxy->fetchClassOf(behaviors) != interpreterProxy->classArray()
	 || interpreterProxy->isImmediate(method) || interpreterProxy->isImmediate(dictClass)) {
		return fail(PrimErrBadArgument);
	}
	nilObj = interpreterProxy->nilObject();
	if ((hash = selectorHash(selector, nilObj)) == 0 || (checkHash = selectorHash(checkSelector, nilObj)) == 0) {
		return interpreterProxy->methodReturnValue(nilObj);
	}
	size = interpreterProxy->slotSizeOf(behaviors);
	for (mask = 63; mask < (size_t)size * 2; mask = mask * 2 + 1) {
	}
	table = calloc(mask + 1, sizeof *table);
	included = malloc((size_t)size + 1);
	if (!table || !included) {
		free(table);
		free(included);
		return fail(PrimErrNoCMemory);
	}
	answer = 1;
	count = 0;
	for (index = 0; answer && index < size; index++) {
		behavior = interpreterProxy->fetchPointerofObject(index, behaviors);
		if (!isBehaviorShaped(behavior, nilObj)) {
			answer = 0;
			break;
		}
		/* the lookup of checkSelector from the class of behavior, up to a
		   class already seen (which reached method) or to the class whose
		   dictionary has it; the classes on the way go into the set */
		klass = interpreterProxy->fetchClassOf(behavior);
		depth = 0;
		while (!*(slot = classSetSlot(table, mask, klass))) {
			if (!isBehaviorShaped(klass, nilObj) || depth >= UP_LOOKUP_MAX_DEPTH
			 || (dict = interpreterProxy->fetchPointerofObject(1, klass)) == nilObj) {
				answer = 0;
				break;
			}
			path[depth++] = klass;
			found = lookupInDictionary(dict, checkSelector, checkHash, dictClass, nilObj, 1, &value);
			if (found) {
				answer = found == 1 && value == method;
				break;
			}
			if ((klass = interpreterProxy->superclassOf(klass)) == nilObj) {
				answer = 0;
				break;
			}
		}
		if (!answer) {
			break;
		}
		for (step = 0; step < depth; step++) {
			*classSetSlot(table, mask, path[step]) = path[step];
		}
		/* then behavior includesSelector: selector, as that method reads it */
		found = lookupInDictionary(interpreterProxy->fetchPointerofObject(1, behavior),
			selector, hash, dictClass, nilObj, 0, &value);
		if (found == UP_LOOKUP_UNKNOWN) {
			answer = 0;
			break;
		}
		included[index] = (unsigned char)found;
		count += found;
	}
	free(table);
	if (!answer) {
		free(included);
		return interpreterProxy->methodReturnValue(nilObj);
	}
	if (!(result = instantiate(interpreterProxy->classArray(), count))) {
		free(included);
		return 0;
	}
	for (index = 0, count = 0; index < size; index++) {
		if (included[index]) {
			interpreterProxy->storePointerofObjectwithValue(count++, result,
				interpreterProxy->fetchPointerofObject(index, behaviors));
		}
	}
	free(included);
	return interpreterProxy->methodReturnValue(result);
}


#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "UtilsPlugin";
void* UtilsPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitive_canunderstand\000\000", (void*)primitive_canunderstand},
	{(void*)_m, "primitive_decasteljau\000\002", (void*)primitive_decasteljau},
	{(void*)_m, "primitive_fma\000\000", (void*)primitive_fma},
	{(void*)_m, "primitive_implementors\000\000", (void*)primitive_implementors},
	{(void*)_m, "primitive_info\000\000", (void*)primitive_info},
	{(void*)_m, "primitive_parsenumber\000\001", (void*)primitive_parsenumber},
	{(void*)_m, "primitive_printfloat\000\000", (void*)primitive_printfloat},
	{(void*)_m, "primitive_printinteger\000\000", (void*)primitive_printinteger},
	{(void*)_m, "primitive_randomknuth_init\000\000", (void*)primitive_randomknuth_init},
	{(void*)_m, "primitive_randomknuth_next\000\001", (void*)primitive_randomknuth_next},
	{(void*)_m, "primitive_randomknuth_start\000\002", (void*)primitive_randomknuth_start},
	{(void*)_m, "primitive_splitmix64_fill\000\000", (void*)primitive_splitmix64_fill},
	{(void*)_m, "primitive_splitmix64_next\000\000", (void*)primitive_splitmix64_next},
	{(void*)_m, "primitive_splitmix64_nextfloat\000\000", (void*)primitive_splitmix64_nextfloat},
	{(void*)_m, "primitive_strtok_r\000\000", (void*)primitive_strtok_r},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* ifdef SQUEAK_BUILTIN_PLUGIN */

EXPORT(signed char) primitive_canunderstandAccessorDepth = 0;
EXPORT(signed char) primitive_decasteljauAccessorDepth = 2;
EXPORT(signed char) primitive_fmaAccessorDepth = 0;
EXPORT(signed char) primitive_implementorsAccessorDepth = 0;
EXPORT(signed char) primitive_infoAccessorDepth = 0;
EXPORT(signed char) primitive_parsenumberAccessorDepth = 1;
EXPORT(signed char) primitive_printfloatAccessorDepth = 0;
EXPORT(signed char) primitive_printintegerAccessorDepth = 0;
EXPORT(signed char) primitive_randomknuth_initAccessorDepth = 0;
EXPORT(signed char) primitive_randomknuth_nextAccessorDepth = 1;
EXPORT(signed char) primitive_randomknuth_startAccessorDepth = 2;
EXPORT(signed char) primitive_splitmix64_fillAccessorDepth = 0;
EXPORT(signed char) primitive_splitmix64_nextAccessorDepth = 0;
EXPORT(signed char) primitive_splitmix64_nextfloatAccessorDepth = 0;
EXPORT(signed char) primitive_strtok_rAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
