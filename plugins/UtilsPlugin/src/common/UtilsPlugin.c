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
 *                           primCanUnderstand:in:checks:
 *   primitive_implementors  VMPrimitiveOverrides class>>
 *                           primImplementorsOf:in:checks:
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
 * The probe stands for Pharo's code only where that code would run the
 * methods the image passes in checks, an Array { dictionaryClass.
 * behaviorPairs. dictionaryPairs }: each pairs Array holds selector, method,
 * selector, method... (1 to UP_LOOKUP_MAX_CHECKS pairs).  Before a
 * behavior's dictionary is read, the VM's lookup of every selector of
 * behaviorPairs from the class of that behavior (the messages Pharo's code
 * sends to it: methodDict, superclass...) must reach its method; and before
 * any dictionary is read, the lookup of every selector of dictionaryPairs
 * from dictionaryClass (the messages sent to the dictionaries: scanFor:...)
 * must too.  The VM's lookup: from the class through the superclasses, in
 * dictionaries of the class dictionaryClass whose sizes are powers of two;
 * a nil methodDict on the way (the VM would send cannotInterpret:), a key
 * whose method is nil (the VM would run nil), a selector found nowhere or
 * another method mean that it does not.
 *
 * The primitives answer nil when Pharo's code must answer: an immediate
 * selector, or one whose hash is not assigned yet (0: basicIdentityHash
 * would assign one); a lookup of the checks that does not reach the methods;
 * a dictionary that is not of the class dictionaryClass; fewer keys than its
 * array has (basicAt: would fail); a full table without the selector
 * (scanFor: answers 0, and Pharo's code fails); a forwarder met as a
 * behavior, a dictionary, a key or a value (the VM's lookup and basicAt:
 * follow it, a plugin cannot); a chain of superclasses deeper than
 * UP_LOOKUP_MAX_DEPTH, or a lookup of the checks longer than UP_PATH_LEVELS
 * (primitive_canunderstand).  primitive_implementors answers nil only for
 * its selector, the checks of dictionaryClass and memory: for one element it
 * cannot read it answers that element's index instead.  The superclasses are
 * read from the slots: a forwarder there is not a behavior.  They fail only
 * on arguments of the wrong kind. */

#define UP_LOOKUP_UNKNOWN (-1)
#define UP_LOOKUP_MAX_DEPTH 1024
#define UP_LOOKUP_MAX_CHECKS 8

/* The loops read the objects as the VM lays them out (Spur, little-endian,
 * as selectorHash reads the hash): a 64-bit header (the class index in bits
 * 0 to 21, the format in bits 24 to 28, the number of slots in bits 56 to
 * 63, 255 meaning more, which slotSizeOf answers), then the slots, each a
 * sqInt.  A forwarder's class index is 8 (isForwardedObjectClassIndexPun),
 * that of a free chunk 0; a class's identity hash is its class index. */
#define UP_HEADER(oop) (*(uint64_t *)(uintptr_t)(oop))
#define UP_SLOT(oop, index) (((sqInt *)(uintptr_t)((oop) + 8))[index])
#define UP_IS_IMMEDIATE(oop) (((oop) & (sizeof(sqInt) == 8 ? 7 : 3)) != 0)
#define UP_CLASS_INDEX(oop) ((uint32_t)UP_HEADER(oop) & 0x3FFFFF)
#define UP_HASH(oop) ((uint32_t)(UP_HEADER(oop) >> 32) & 0x3FFFFF)
#define UP_IS_FORWARDER(oop) ((UP_HEADER(oop) & 0x3FFFF7) == 0)

static sqInt
numSlotsOf(sqInt oop)
{
	unsigned count = (unsigned)(UP_HEADER(oop) >> 56);

	return count < 255 ? (sqInt)count : interpreterProxy->slotSizeOf(oop);
}

static int
isForwarder(sqInt oop)
{
	return !UP_IS_IMMEDIATE(oop) && UP_IS_FORWARDER(oop);
}

/* The identity hash of selector, or 0 when it has none or is immediate */
static uint32_t
selectorHash(sqInt selector)
{
	if (UP_IS_IMMEDIATE(selector) || isForwarder(selector)) {
		return 0;
	}
	/* bits 0 to 21 of the second 32-bit word of the header */
	return UP_HASH(selector);
}

/* A method dictionary ready to be probed */
typedef struct {
	sqInt dict;
	sqInt array;
	sqInt finish;
} upDictionary;

/* 1 (d is ready), 0 (dict is nil: an empty dictionary) or
 * UP_LOOKUP_UNKNOWN.  vmStyle 1, the VM's lookup: the size of the array
 * must be a power of two, for which the VM probes in the same order. */
static int
prepareDictionary(sqInt dict, sqInt dictClass, uint32_t arrayIndex, sqInt nilObj, int vmStyle,
	upDictionary *d)
{
	sqInt array, finish;

	if (dict == nilObj) {
		return 0;
	}
	if (UP_IS_IMMEDIATE(dict) || interpreterProxy->fetchClassOf(dict) != dictClass) {
		return UP_LOOKUP_UNKNOWN;
	}
	array = UP_SLOT(dict, 1);
	/* a forwarder's class index is not Array's */
	if (UP_IS_IMMEDIATE(array) || UP_CLASS_INDEX(array) != arrayIndex) {
		return UP_LOOKUP_UNKNOWN;
	}
	finish = numSlotsOf(array);
	if (finish <= 0 || numSlotsOf(dict) - 2 < finish || (vmStyle && (finish & (finish - 1)) != 0)) {
		return UP_LOOKUP_UNKNOWN;
	}
	d->dict = dict;
	d->array = array;
	d->finish = finish;
	return 1;
}

/* Whether the dictionary has selector: 1 (*valuePtr: the value), 0 or
 * UP_LOOKUP_UNKNOWN.  Pharo's code (vmStyle 0) reads the value at the index
 * where scanFor: stops, at the selector or at a nil key; the VM's lookup
 * (vmStyle 1) stops at a nil key, and a key whose value is nil is
 * UP_LOOKUP_UNKNOWN (the VM would run nil). */
static int
probeDictionary(const upDictionary *d, sqInt selector, uint32_t hash, sqInt nilObj, int vmStyle,
	sqInt *valuePtr)
{
	sqInt key, value, start, index;

	start = vmStyle ? (sqInt)(hash & (uint32_t)(d->finish - 1)) : (sqInt)(hash % (uint32_t)d->finish);
	index = start;
	do {
		key = UP_SLOT(d->dict, 2 + index);
		if (key == selector || key == nilObj) {
			if (vmStyle && key == nilObj) {
				return 0;
			}
			value = UP_SLOT(d->array, index);
			if (value == nilObj) {
				return vmStyle ? UP_LOOKUP_UNKNOWN : 0;
			}
			if (isForwarder(value)) {
				return UP_LOOKUP_UNKNOWN;
			}
			*valuePtr = value;
			return 1;
		}
		if (isForwarder(key)) {
			return UP_LOOKUP_UNKNOWN;
		}
		if (++index == d->finish) {
			index = 0;
		}
	} while (index != start);
	return UP_LOOKUP_UNKNOWN;
}

/* Whether dict has selector, as Pharo's code reads it: 1 (*valuePtr: the
 * value), 0 or UP_LOOKUP_UNKNOWN */
static int
lookupInDictionary(sqInt dict, sqInt selector, uint32_t hash, sqInt dictClass, uint32_t arrayIndex,
	sqInt nilObj, sqInt *valuePtr)
{
	upDictionary d;
	int ready = prepareDictionary(dict, dictClass, arrayIndex, nilObj, 0, &d);

	return ready == 1 ? probeDictionary(&d, selector, hash, nilObj, 0, valuePtr) : ready;
}

/* A pointers object of at least 3 slots (superclass, methodDict, format) */
static int
isBehaviorShaped(sqInt behavior)
{
	return !UP_IS_IMMEDIATE(behavior) && !UP_IS_FORWARDER(behavior)
	    && ((unsigned)(UP_HEADER(behavior) >> 24) & 0x1F) <= 5 && numSlotsOf(behavior) >= 3;
}

/* The selectors and methods of a pairs Array of checks */
typedef struct {
	sqInt selector[UP_LOOKUP_MAX_CHECKS];
	sqInt method[UP_LOOKUP_MAX_CHECKS];
	uint32_t hash[UP_LOOKUP_MAX_CHECKS];
	int count;
} upChecks;

/* 1, or 0 for an argument of the wrong kind (not an Array of 1 to
 * UP_LOOKUP_MAX_CHECKS pairs, an immediate method); *hashed is 0 when a
 * selector has no identity hash (no dictionary can have it) */
static int
readChecks(sqInt pairs, upChecks *checks, int *hashed)
{
	sqInt size;
	int index;

	if (interpreterProxy->isImmediate(pairs) || interpreterProxy->fetchClassOf(pairs) != interpreterProxy->classArray()) {
		return 0;
	}
	size = interpreterProxy->slotSizeOf(pairs);
	if (size < 2 || size > 2 * UP_LOOKUP_MAX_CHECKS || (size & 1)) {
		return 0;
	}
	checks->count = (int)(size / 2);
	for (index = 0; index < checks->count; index++) {
		checks->selector[index] = interpreterProxy->fetchPointerofObject(2 * index, pairs);
		checks->method[index] = interpreterProxy->fetchPointerofObject(2 * index + 1, pairs);
		if (interpreterProxy->isImmediate(checks->method[index])) {
			return 0;
		}
		if ((checks->hash[index] = selectorHash(checks->selector[index])) == 0) {
			*hashed = 0;
		}
	}
	return 1;
}

/* A set of classes (open addressing, no deletion; no object moves during a
 * primitive): the classes whose lookup of the checks reaches the methods
 * (good) and some whose lookup does not.  An entry belongs to the set when
 * its stamp is the set's: a new stamp empties it.  The table grows. */
typedef struct {
	sqInt oop;
	uint32_t stamp;
	uint32_t good;
} upClassEntry;

typedef struct {
	upClassEntry *table;
	size_t mask;
	size_t count;
	uint32_t stamp;
} upClassSet;

static upClassEntry *
classSetSlot(upClassSet *set, sqInt oop)
{
	size_t index = (size_t)(((uint64_t)oop >> 3) * 0x9E3779B97F4A7C15ULL >> 20);
	upClassEntry *entry;

	for (index &= set->mask;; index = (index + 1) & set->mask) {
		entry = &set->table[index];
		if (entry->stamp != set->stamp || entry->oop == oop) {
			return entry;
		}
	}
}

/* Adds oop (not in the set): 1, or 0 when there is no memory to grow: the
 * set never becomes more than half full, so that every probe meets a free
 * entry */
static int
classSetAdd(upClassSet *set, sqInt oop, uint32_t good)
{
	upClassEntry *entry, *old;
	size_t index, oldSize;

	if ((set->count + 1) * 2 > set->mask + 1) {
		old = set->table;
		oldSize = set->mask + 1;
		if (!(set->table = calloc(oldSize * 2, sizeof *set->table))) {
			set->table = old;
			return 0;
		}
		set->mask = oldSize * 2 - 1;
		for (index = 0; index < oldSize; index++) {
			if (old[index].stamp == set->stamp) {
				*classSetSlot(set, old[index].oop) = old[index];
			}
		}
		free(old);
	}
	entry = classSetSlot(set, oop);
	entry->oop = oop;
	entry->stamp = set->stamp;
	entry->good = good;
	set->count++;
	return 1;
}

/* Whether the VM's lookup of every selector of checks from klass reaches its
 * method: 1, 0, or UP_LOOKUP_UNKNOWN when the set has no room for the
 * classes walked.  The classes known to be good stop the walk; those found
 * good or not join the set: a class on the path is good when every selector
 * is found at its level or above. */
static int
checkLookup(sqInt klass, upChecks *checks, sqInt dictClass, uint32_t arrayIndex, sqInt nilObj, upClassSet *set)
{
	sqInt path[UP_LOOKUP_MAX_DEPTH];
	sqInt start, value;
	upDictionary d;
	upClassEntry *entry;
	size_t depth, top, step;
	unsigned resolved, all;
	int index, found;

	all = (1u << checks->count) - 1;
	start = klass;
	resolved = 0;
	depth = 0;
	top = UP_LOOKUP_MAX_DEPTH;	/* the lowest level where a selector was found */
	for (;;) {
		entry = classSetSlot(set, klass);
		if (entry->stamp == set->stamp) {
			if (entry->good) {
				/* the selectors not found yet are found where klass finds them */
				break;
			}
			if (depth == 0) {
				return 0;
			}
		}
		/* a nil methodDict: the VM would send cannotInterpret: */
		if (!isBehaviorShaped(klass) || depth >= UP_LOOKUP_MAX_DEPTH
		 || prepareDictionary(UP_SLOT(klass, 1), dictClass, arrayIndex, nilObj, 1, &d) != 1) {
			goto bad;
		}
		path[depth] = klass;
		for (index = 0; index < checks->count; index++) {
			if (resolved & (1u << index)) {
				continue;
			}
			found = probeDictionary(&d, checks->selector[index], checks->hash[index], nilObj, 1, &value);
			if (found == UP_LOOKUP_UNKNOWN || (found == 1 && value != checks->method[index])) {
				goto bad;
			}
			if (found == 1) {
				resolved |= 1u << index;
				if (top > depth) {
					top = depth;
				}
			}
		}
		depth++;
		if (resolved == all) {
			break;
		}
		/* a forwarder is not behavior-shaped: the walk then stops */
		if ((klass = UP_SLOT(klass, 0)) == nilObj) {
			goto bad;
		}
	}
	/* path[0 .. top] are good, or the whole path when every selector was
	   found at or above the last level walked or the known good class */
	for (step = 0; step < depth && step <= top; step++) {
		if (!classSetAdd(set, path[step], 1)) {
			return UP_LOOKUP_UNKNOWN;
		}
	}
	return 1;
bad:
	/* only the class the walk started from is known to be bad (no room:
	   it is walked again next time) */
	classSetAdd(set, start, 0);
	return 0;
}

/* The checks Array { dictionaryClass. behaviorPairs. dictionaryPairs }: 1,
 * or 0 for an argument of the wrong kind; *usable is 0 when the probe cannot
 * stand for Pharo's code (a selector without a hash) */
static int
readLookupChecks(sqInt checksArray, sqInt *dictClass, upChecks *behaviorChecks,
	upChecks *dictChecks, int *usable)
{
	*usable = 1;
	if (UP_IS_IMMEDIATE(checksArray) || interpreterProxy->fetchClassOf(checksArray) != interpreterProxy->classArray()
	 || interpreterProxy->slotSizeOf(checksArray) != 3) {
		return 0;
	}
	*dictClass = interpreterProxy->fetchPointerofObject(0, checksArray);
	return !UP_IS_IMMEDIATE(*dictClass)
	    && readChecks(interpreterProxy->fetchPointerofObject(1, checksArray), behaviorChecks, usable)
	    && readChecks(interpreterProxy->fetchPointerofObject(2, checksArray), dictChecks, usable);
}

/* primitive_canunderstand keeps, from call to call, the lookups of the
 * checks it walked: for each class, the path of classes up to the one where
 * every selector was found, and what each level held (its superclass, its
 * methodDict, that dictionary's array and tally, and where the selectors
 * were found, with their methods).  A path is used again only when every
 * level still holds the same, and only while no garbage collection moved
 * objects (statNumGCs) and the checks are the same Array.  MethodDictionary's
 * at:put: of a new key changes the tally, its removeKey: puts a copy of the
 * array, its growth a new dictionary (becomeForward:), and
 * Behavior>>methodDict: and superclass changes the slots: these are seen.
 * A key stored into a dictionary with basicAt:put:, leaving the tally and
 * the array as they were, is not. */

#define UP_PATH_LEVELS 32
#define UP_PATH_CACHE 64

typedef struct {
	sqInt klass;
	sqInt dict;
	sqInt array;
	sqInt tally;
} upLevel;

typedef struct {
	int level;
	sqInt index;
	sqInt key;
	sqInt value;
} upFound;

typedef struct {
	sqInt start;	/* the class the lookups start from, 0 when empty */
	int length;
	int lowest;	/* the lowest level where a selector was found */
	int foundCount;
	upLevel level[UP_PATH_LEVELS];
	upFound found[UP_LOOKUP_MAX_CHECKS];
} upPath;

static struct {
	sqInt checksArray;
	sqInt gcs;
	sqInt dictClass;
	upChecks behaviorChecks;
	upChecks dictChecks;
	int usable;
	upPath dictPath;
	upPath path[UP_PATH_CACHE];
} lookupCache;

/* Whether path still holds what its levels held */
static int
pathHolds(const upPath *path)
{
	const upLevel *level;
	const upFound *found;
	int index;

	if (!path->start) {
		return 0;
	}
	for (index = 0; index < path->length; index++) {
		level = &path->level[index];
		if (UP_IS_FORWARDER(level->klass) || UP_SLOT(level->klass, 1) != level->dict
		 || UP_IS_FORWARDER(level->dict) || UP_SLOT(level->dict, 0) != level->tally || UP_SLOT(level->dict, 1) != level->array
		 || UP_IS_FORWARDER(level->array)
		 || (index + 1 < path->length && UP_SLOT(level->klass, 0) != path->level[index + 1].klass)) {
			return 0;
		}
	}
	for (index = 0; index < path->foundCount; index++) {
		found = &path->found[index];
		level = &path->level[found->level];
		if (UP_SLOT(level->dict, 2 + found->index) != found->key || UP_SLOT(level->array, found->index) != found->value) {
			return 0;
		}
	}
	return 1;
}

/* The VM's lookup of every selector of checks from klass, into path: 1 when
 * every one reaches its method, 0 when not or when the path would be longer
 * than UP_PATH_LEVELS (path is then empty) */
static int
walkLookup(sqInt klass, const upChecks *checks, sqInt dictClass, uint32_t arrayIndex, sqInt nilObj, upPath *path)
{
	upDictionary d;
	upLevel *level;
	upFound *found;
	unsigned resolved, all;
	sqInt index, value;
	int check, answer;

	all = (1u << checks->count) - 1;
	resolved = 0;
	path->start = 0;
	path->length = 0;
	path->lowest = UP_PATH_LEVELS;
	path->foundCount = 0;
	for (;;) {
		/* a nil methodDict: the VM would send cannotInterpret: */
		if (path->length >= UP_PATH_LEVELS || !isBehaviorShaped(klass)
		 || prepareDictionary(UP_SLOT(klass, 1), dictClass, arrayIndex, nilObj, 1, &d) != 1) {
			return 0;
		}
		level = &path->level[path->length];
		level->klass = klass;
		level->dict = d.dict;
		level->array = d.array;
		level->tally = UP_SLOT(d.dict, 0);
		for (check = 0; check < checks->count; check++) {
			if (resolved & (1u << check)) {
				continue;
			}
			answer = probeDictionary(&d, checks->selector[check], checks->hash[check], nilObj, 1, &value);
			if (answer == UP_LOOKUP_UNKNOWN || (answer == 1 && value != checks->method[check])) {
				return 0;
			}
			if (answer == 1) {
				/* where the probe stopped: the key is the selector */
				for (index = (sqInt)(checks->hash[check] & (uint32_t)(d.finish - 1));
				     UP_SLOT(d.dict, 2 + index) != checks->selector[check];
				     index = (index + 1) & (d.finish - 1)) {
				}
				found = &path->found[path->foundCount++];
				found->level = path->length;
				found->index = index;
				found->key = checks->selector[check];
				found->value = value;
				resolved |= 1u << check;
				if (path->lowest > path->length) {
					path->lowest = path->length;
				}
			}
		}
		path->length++;
		if (resolved == all) {
			path->start = path->level[0].klass;
			return 1;
		}
		/* a forwarder is not behavior-shaped: the walk then stops */
		if ((klass = UP_SLOT(klass, 0)) == nilObj) {
			return 0;
		}
	}
}

/* Whether the VM's lookup of every selector of the behavior checks from
 * klass reaches its method, by a path kept from an earlier call (*pathPtr)
 * or walked now */
static int
lookupReaches(sqInt klass, uint32_t arrayIndex, sqInt nilObj, const upPath **pathPtr)
{
	upPath *path = &lookupCache.path[(((uint64_t)klass >> 3) * 0x9E3779B97F4A7C15ULL >> 32) & (UP_PATH_CACHE - 1)];

	*pathPtr = path;
	if (path->start == klass && pathHolds(path)) {
		return 1;
	}
	return walkLookup(klass, &lookupCache.behaviorChecks, lookupCache.dictClass, arrayIndex, nilObj, path);
}

/* VMPrimitiveOverrides class>>primCanUnderstand: selector in: aBehavior
 * checks: checks: true or false, as Pharo's Behavior>>canUnderstand:
 * answers (aBehavior or a superclass has selector in its method
 * dictionary), or nil */
EXPORT(sqInt)
primitive_canunderstand(void)
{
	sqInt selector, behavior, checksArray, nilObj, value, depth, klass, gcs;
	const upPath *path;
	uint32_t hash, arrayIndex;
	int found, index, onPath, base;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return fail(PrimErrBadNumArgs);
	}
	selector = interpreterProxy->stackValue(2);
	behavior = interpreterProxy->stackValue(1);
	checksArray = interpreterProxy->stackValue(0);
	nilObj = interpreterProxy->nilObject();
	arrayIndex = UP_HASH(interpreterProxy->classArray());
	gcs = interpreterProxy->statNumGCs();
	if (checksArray != lookupCache.checksArray || gcs != lookupCache.gcs) {
		/* objects may have moved, or the checks are others: the paths are
		   forgotten, the checks read again */
		lookupCache.checksArray = 0;
		lookupCache.dictPath.start = 0;
		for (index = 0; index < UP_PATH_CACHE; index++) {
			lookupCache.path[index].start = 0;
		}
		if (!readLookupChecks(checksArray, &lookupCache.dictClass, &lookupCache.behaviorChecks,
		                      &lookupCache.dictChecks, &lookupCache.usable)) {
			return fail(PrimErrBadArgument);
		}
		lookupCache.checksArray = checksArray;
		lookupCache.gcs = gcs;
	}
	found = UP_LOOKUP_UNKNOWN;
	if (lookupCache.usable && (hash = selectorHash(selector)) != 0
	 && ((lookupCache.dictPath.start == lookupCache.dictClass && pathHolds(&lookupCache.dictPath))
	     || walkLookup(lookupCache.dictClass, &lookupCache.dictChecks, lookupCache.dictClass, arrayIndex, nilObj,
	                   &lookupCache.dictPath))) {
		found = 0;
		path = NULL;
		base = 0;
		for (depth = 0; found == 0 && behavior != nilObj; depth++) {
			if (!isBehaviorShaped(behavior) || depth >= UP_LOOKUP_MAX_DEPTH) {
				found = UP_LOOKUP_UNKNOWN;
				break;
			}
			/* the class of a superclass is, as a rule, the next level of the
			   path of the class of its subclass, already checked */
			klass = interpreterProxy->fetchClassOf(behavior);
			onPath = path && depth - base < path->length && depth - base <= path->lowest
			      && path->level[depth - base].klass == klass;
			if (!onPath) {
				if (!lookupReaches(klass, arrayIndex, nilObj, &path)) {
					found = UP_LOOKUP_UNKNOWN;
					break;
				}
				/* the levels of this path are counted from depth */
				base = (int)depth;
			}
			found = lookupInDictionary(UP_SLOT(behavior, 1), selector, hash, lookupCache.dictClass, arrayIndex, nilObj, &value);
			/* a forwarder is not behavior-shaped: the loop then answers nil */
			behavior = UP_SLOT(behavior, 0);
		}
	}
	return interpreterProxy->methodReturnValue(found == UP_LOOKUP_UNKNOWN ? nilObj
		: found ? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}

/* VMPrimitiveOverrides class>>primImplementorsOf: selector in: behaviors
 * checks: checks: a new Array, in the order of the elements of the Array
 * behaviors, of those whose method dictionary has selector, as [ :class |
 * class includesSelector: selector ] selects them, and of the index (a
 * SmallInteger, from 1) of each element the image must ask: one that is not
 * a behavior, whose class's lookup of the checks does not reach the
 * methods, or whose dictionary the probe cannot read.  nil when the probe
 * cannot stand for Pharo's code at all (the selector, the checks of the
 * dictionaries' class) or memory is short. */
EXPORT(sqInt)
primitive_implementors(void)
{
	sqInt selector, behaviors, dictClass, nilObj, result;
	sqInt count, size, index, behavior, value;
	upChecks checks, dictChecks;
	upClassSet set;
	uint32_t hash, arrayIndex;
	int found, usable;
	unsigned char *included;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return fail(PrimErrBadNumArgs);
	}
	selector = interpreterProxy->stackValue(2);
	behaviors = interpreterProxy->stackValue(1);
	if (interpreterProxy->isImmediate(behaviors) || interpreterProxy->fetchClassOf(behaviors) != interpreterProxy->classArray()) {
		return fail(PrimErrBadArgument);
	}
	nilObj = interpreterProxy->nilObject();
	arrayIndex = UP_HASH(interpreterProxy->classArray());
	size = interpreterProxy->slotSizeOf(behaviors);
	set.mask = 63;
	set.count = 0;
	set.stamp = 1;
	if (!(set.table = calloc(set.mask + 1, sizeof *set.table))) {
		return fail(PrimErrNoCMemory);
	}
	if (!readLookupChecks(interpreterProxy->stackValue(0), &dictClass, &checks, &dictChecks, &usable)) {
		free(set.table);
		return fail(PrimErrBadArgument);
	}
	if (usable) {
		/* the dictionaries' class is checked apart: its classes leave the
		   set, which then holds those of the behaviors' classes */
		usable = checkLookup(dictClass, &dictChecks, dictClass, arrayIndex, nilObj, &set) == 1;
		set.stamp++;
		set.count = 0;
	}
	if (!usable || (hash = selectorHash(selector)) == 0) {
		free(set.table);
		return interpreterProxy->methodReturnValue(nilObj);
	}
	/* 0: not selected, 1: selected, 2: asked */
	if (!(included = malloc((size_t)size + 1))) {
		free(set.table);
		return fail(PrimErrNoCMemory);
	}
	count = 0;
	for (index = 0; index < size; index++) {
		behavior = interpreterProxy->fetchPointerofObject(index, behaviors);
		found = UP_LOOKUP_UNKNOWN;
		if (isBehaviorShaped(behavior)) {
			switch (checkLookup(interpreterProxy->fetchClassOf(behavior), &checks, dictClass, arrayIndex, nilObj, &set)) {
			case 1:
				/* then behavior includesSelector: selector, as that method reads it */
				found = lookupInDictionary(UP_SLOT(behavior, 1), selector, hash, dictClass, arrayIndex, nilObj, &value);
				break;
			case 0:
				break;
			default:
				/* no memory for the set */
				free(set.table);
				free(included);
				return interpreterProxy->methodReturnValue(nilObj);
			}
		}
		included[index] = found == UP_LOOKUP_UNKNOWN ? 2 : (unsigned char)found;
		count += included[index] != 0;
	}
	free(set.table);
	if (!(result = instantiate(interpreterProxy->classArray(), count))) {
		free(included);
		return 0;
	}
	for (index = 0, count = 0; index < size; index++) {
		if (included[index] == 1) {
			interpreterProxy->storePointerofObjectwithValue(count++, result,
				interpreterProxy->fetchPointerofObject(index, behaviors));
		} else if (included[index] == 2) {
			interpreterProxy->storePointerofObjectwithValue(count++, result,
				interpreterProxy->integerObjectOf(index + 1));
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
