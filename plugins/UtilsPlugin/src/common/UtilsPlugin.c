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
 * and those of the blocks of SHA-256 and of the lookups in method
 * dictionaries (new in version 1.4):
 *
 *   primitive_sha256        VMPrimitiveOverrides class>>primSHA256:bytes:from:to:
 *   primitive_canunderstand VMPrimitiveOverrides class>>
 *                           primCanUnderstand:in:checks:
 *   primitive_implementors  VMPrimitiveOverrides class>>
 *                           primImplementorsOf:in:from:to:checks:
 *                           (VM-Plugins-Primitives-Overrides-Support)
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
EXPORT(sqInt) primitive_sha256(void);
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

/* The first byte of oop when it is an object of bytes the primitives may
 * read (a ByteArray, a ByteString, a LargePositiveInteger...), or NULL.  The
 * proxy's isBytes is also true for a CompiledMethod (its format is above the
 * byte formats), whose firstIndexableField is NULL: the format alone would
 * let a primitive read from address 0 */
static unsigned char *
bytesOf(sqInt oop)
{
	if (interpreterProxy->isImmediate(oop) || !interpreterProxy->isBytes(oop)) {
		return NULL;
	}
	return (unsigned char *)interpreterProxy->firstIndexableField(oop);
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
	aBoolean a Boolean; a CompiledMethod is neither. */
EXPORT(sqInt)
primitive_strtok_r(void)
{
	sqInt receiver, delimiters, result, piece;
	const unsigned char *text, *delimiterBytes;
	unsigned char set[256];
	up_splitter it;
	size_t start, length, count, index;
	int inclusive;

	if (interpreterProxy->methodArgumentCount() != 2) {
		return fail(PrimErrBadNumArgs);
	}
	receiver = interpreterProxy->stackValue(2);
	delimiters = interpreterProxy->stackValue(1);
	if (!(text = bytesOf(receiver))) {
		return fail(PrimErrBadReceiver);
	}
	if (!(delimiterBytes = bytesOf(delimiters)) || !isBooleanAt(0, &inclusive)) {
		return fail(PrimErrBadArgument);
	}
	up_byte_set(set, delimiterBytes, (size_t)interpreterProxy->byteSizeOf(delimiters));

	count = 0;
	up_split_init(&it, text, (size_t)interpreterProxy->byteSizeOf(receiver), set, inclusive);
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
	return bytesOf(oop) != NULL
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
 * the identity hash in the selector's header, which basicIdentityHash
 * answers (ProtoObject's primitive 75).
 *
 * The probe stands for Pharo's code only where that code would run the
 * methods the image passes in checks, an Array { dictionaryClass. anchor.
 * behaviorPairs. dictionaryPairs. selectorPairs }: each pairs Array holds
 * selector, method, selector, method... (1 to UP_LOOKUP_MAX_CHECKS pairs).
 * Before a behavior's dictionary is read, the VM's lookup of every selector
 * of behaviorPairs from the class of that behavior (the messages Pharo's
 * code sends to it: methodDict, superclass...) must reach its method; before
 * any dictionary is read, the lookup of every selector of dictionaryPairs
 * from dictionaryClass (the messages sent to the dictionaries: scanFor:,
 * basicAt:...) must too, and so must the lookup of every selector of
 * selectorPairs from the class of the selector (basicIdentityHash, which
 * scanFor: sends to it).  The VM's lookup (StackInterpreter>>
 * lookupMethodInDictionary:): from the class through the superclasses, in
 * dictionaries of the class dictionaryClass with as many keys as their
 * arrays have slots; a dictionary of at most UP_LINEAR_SEARCH_LIMIT + 1 keys
 * is searched from its first key to its last, a larger one from (hash bitAnd:
 * keys - 1) up to the selector or a nil key; a nil methodDict on the way (the
 * VM would send cannotInterpret:), a key whose method is nil (the VM would
 * run nil), a selector found nowhere or another method mean that it does
 * not.  When a lookup of behaviorPairs fails at anchor (Behavior, which every
 * class's lookup reaches) or above it, or a lookup of dictionaryPairs fails,
 * the checks hold for no behavior: the primitives answer 0, and the image
 * stops calling them with these checks.  A forwarder on the way (a
 * superclass, a dictionary, its array, a key, a value: the VM follows it, a
 * plugin cannot) makes the lookup unknown, never a failure: a dictionary of
 * Behavior that grew (becomeForward:) does not drop the checks.
 *
 * The primitives answer nil when Pharo's code must answer: an immediate
 * selector, or one whose hash is not assigned yet (0: basicIdentityHash
 * would assign one); a lookup of the checks that does not reach the methods;
 * a dictionary that is not of the class dictionaryClass or not shaped as
 * one; fewer keys than its array has (basicAt: would fail); a full table
 * without the selector (scanFor: answers 0, and Pharo's code fails); a
 * forwarder met as a behavior, a dictionary, a key or a value (the VM's
 * lookup and basicAt: follow it, a plugin cannot); a chain of superclasses
 * deeper than UP_LOOKUP_MAX_DEPTH.  primitive_canunderstand answers the
 * SmallInteger 1 instead of nil when the lookup of the behavior checks from
 * the class of the receiver (or of a superclass) does not reach the methods
 * below the anchor, or is longer than UP_PATH_LEVELS: Pharo's code must
 * answer for that behavior whatever the selector, until a method changes.
 * primitive_implementors answers nil only for its selector, the checks of
 * dictionaryClass and of the selector's class, a forwarder on the lookups
 * of the checks, and memory: at the first element it cannot read it stops,
 * and answers that element's index last.  The superclasses are read from the
 * slots: a forwarder there is not a behavior.  They fail only on arguments
 * of the wrong kind. */

#define UP_LOOKUP_UNKNOWN (-1)
#define UP_LOOKUP_STALE (-2)
/* prepareDictionary: the dictionary or its array is a forwarder */
#define UP_LOOKUP_FORWARDER (-3)
/* primitive_canunderstand: the behavior checks fail for this behavior */
#define UP_LOOKUP_FAILS (-4)
#define UP_LOOKUP_MAX_DEPTH 1024
#define UP_LOOKUP_MAX_CHECKS 8
/* StackInterpreter's methodDictLinearSearchLimit */
#define UP_LINEAR_SEARCH_LIMIT 8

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
#define UP_FORMAT(oop) ((unsigned)(UP_HEADER(oop) >> 24) & 0x1F)
#define UP_IS_FORWARDER(oop) ((UP_HEADER(oop) & 0x3FFFF7) == 0)
/* indexable pointers with named slots (MethodDictionary: tally, array) */
#define UP_FORMAT_INDEXABLE_WITH_SLOTS 3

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
	sqInt finish;	/* the size of the array */
	sqInt keys;	/* the number of keys (indexable slots) */
} upDictionary;

/* 1 (d is ready), 0 (dict is nil: an empty dictionary), UP_LOOKUP_FORWARDER
 * (dict or its array is a forwarder) or UP_LOOKUP_UNKNOWN.  The object must
 * be of the class dictClass and shaped as a MethodDictionary (indexable
 * pointers, the slots tally and array, at least one key) before its slots
 * are read.  vmStyle 1, the VM's lookup: as many keys as the array has slots
 * (the VM reads the value at the index of the key). */
static int
prepareDictionary(sqInt dict, sqInt dictClass, uint32_t arrayIndex, sqInt nilObj, int vmStyle,
	upDictionary *d)
{
	sqInt array, finish, keys;

	if (dict == nilObj) {
		return 0;
	}
	if (UP_IS_IMMEDIATE(dict)) {
		return UP_LOOKUP_UNKNOWN;
	}
	if (UP_IS_FORWARDER(dict)) {
		return UP_LOOKUP_FORWARDER;
	}
	if (UP_FORMAT(dict) != UP_FORMAT_INDEXABLE_WITH_SLOTS || numSlotsOf(dict) < 3
	 || interpreterProxy->fetchClassOf(dict) != dictClass) {
		return UP_LOOKUP_UNKNOWN;
	}
	array = UP_SLOT(dict, 1);
	if (UP_IS_IMMEDIATE(array)) {
		return UP_LOOKUP_UNKNOWN;
	}
	if (UP_IS_FORWARDER(array)) {
		return UP_LOOKUP_FORWARDER;
	}
	if (UP_CLASS_INDEX(array) != arrayIndex) {
		return UP_LOOKUP_UNKNOWN;
	}
	finish = numSlotsOf(array);
	keys = numSlotsOf(dict) - 2;
	if (finish <= 0 || keys < finish || (vmStyle && keys != finish)) {
		return UP_LOOKUP_UNKNOWN;
	}
	d->dict = dict;
	d->array = array;
	d->finish = finish;
	d->keys = keys;
	return 1;
}

/* The value at index of a key that is the selector: 1 (*valuePtr: the
 * value), or UP_LOOKUP_UNKNOWN for a nil value (the VM would run nil) or a
 * forwarder (*indexPtr: -1) */
static int
foundValue(const upDictionary *d, sqInt index, sqInt nilObj, sqInt *valuePtr, sqInt *indexPtr)
{
	sqInt value = UP_SLOT(d->array, index);

	*indexPtr = index;
	if (value == nilObj) {
		return UP_LOOKUP_UNKNOWN;
	}
	if (isForwarder(value)) {
		*indexPtr = -1;
		return UP_LOOKUP_UNKNOWN;
	}
	*valuePtr = value;
	return 1;
}

/* Whether the dictionary has selector: 1 (*valuePtr: the value), 0 or
 * UP_LOOKUP_UNKNOWN.  Pharo's code (vmStyle 0) reads the value at the index
 * where scanFor: stops, at the selector or at a nil key.  The VM's lookup of
 * a dictionary of more than UP_LINEAR_SEARCH_LIMIT + 1 keys (vmStyle 1;
 * smaller ones: probeChecks) stops at a nil key from (hash bitAnd: keys - 1),
 * and a key whose value is nil is UP_LOOKUP_UNKNOWN (the VM would run nil).
 * *indexPtr: the index where the probe stopped, -1 at a forwarder, -2 for a
 * full table. */
static int
probeDictionary(const upDictionary *d, sqInt selector, uint32_t hash, sqInt nilObj, int vmStyle,
	sqInt *valuePtr, sqInt *indexPtr)
{
	sqInt key, value, start, index;

	/* vmStyle: keys == finish, so that the VM's mask is finish - 1 */
	start = vmStyle ? (sqInt)(hash & (uint32_t)(d->finish - 1)) : (sqInt)(hash % (uint32_t)d->finish);
	index = start;
	do {
		key = UP_SLOT(d->dict, 2 + index);
		if (key == selector || key == nilObj) {
			*indexPtr = index;
			if (vmStyle && key == nilObj) {
				return 0;
			}
			value = UP_SLOT(d->array, index);
			if (value == nilObj) {
				return vmStyle ? UP_LOOKUP_UNKNOWN : 0;
			}
			if (isForwarder(value)) {
				*indexPtr = -1;
				return UP_LOOKUP_UNKNOWN;
			}
			*valuePtr = value;
			return 1;
		}
		if (isForwarder(key)) {
			*indexPtr = -1;
			return UP_LOOKUP_UNKNOWN;
		}
		if (++index == d->finish) {
			index = 0;
		}
	} while (index != start);
	*indexPtr = -2;
	return UP_LOOKUP_UNKNOWN;
}

/* Whether dict has selector, as Pharo's code reads it: 1 (*valuePtr: the
 * value), 0 or UP_LOOKUP_UNKNOWN */
static int
lookupInDictionary(sqInt dict, sqInt selector, uint32_t hash, sqInt dictClass, uint32_t arrayIndex,
	sqInt nilObj, sqInt *valuePtr)
{
	upDictionary d;
	sqInt index;
	int ready = prepareDictionary(dict, dictClass, arrayIndex, nilObj, 0, &d);

	return ready == 1 ? probeDictionary(&d, selector, hash, nilObj, 0, valuePtr, &index)
	     : ready == 0 ? 0 : UP_LOOKUP_UNKNOWN;
}

/* A pointers object of at least 3 slots (superclass, methodDict, format) */
static int
isBehaviorShaped(sqInt behavior)
{
	return !UP_IS_IMMEDIATE(behavior) && !UP_IS_FORWARDER(behavior)
	    && UP_FORMAT(behavior) <= 5 && numSlotsOf(behavior) >= 3;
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

/* What the VM's lookup finds in the dictionary for each selector of checks
 * whose bit is set in pending: answers[check], values[check] and
 * indexes[check] as probeDictionary answers them.  A dictionary of at most
 * UP_LINEAR_SEARCH_LIMIT + 1 keys is searched from its first key to its last
 * (StackInterpreter>>lookupMethodInDictionary:), once for all the selectors:
 * the first key that is the selector is found; a forwarder key before it is
 * UP_LOOKUP_UNKNOWN (the VM compares its target); none is 0 (index -3). */
static void
probeChecks(const upDictionary *d, const upChecks *checks, unsigned pending, sqInt nilObj, int *answers,
	sqInt *values, sqInt *indexes)
{
	sqInt key, index;
	unsigned left;
	int check;

	if (d->keys - 1 > UP_LINEAR_SEARCH_LIMIT) {
		for (check = 0; check < checks->count; check++) {
			if (pending & (1u << check)) {
				answers[check] = probeDictionary(d, checks->selector[check], checks->hash[check], nilObj, 1,
					&values[check], &indexes[check]);
			}
		}
		return;
	}
	for (check = 0; check < checks->count; check++) {
		answers[check] = 0;
		indexes[check] = -3;
	}
	left = pending;
	for (index = 0; left != 0 && index < d->keys; index++) {
		key = UP_SLOT(d->dict, 2 + index);
		if (key == nilObj) {
			continue;
		}
		if (isForwarder(key)) {
			for (check = 0; check < checks->count; check++) {
				if (left & (1u << check)) {
					answers[check] = UP_LOOKUP_UNKNOWN;
					indexes[check] = -1;
				}
			}
			return;
		}
		for (check = 0; check < checks->count; check++) {
			if ((left & (1u << check)) && key == checks->selector[check]) {
				answers[check] = foundValue(d, index, nilObj, &values[check], &indexes[check]);
				left &= ~(1u << check);
			}
		}
	}
}

/* What a lookup of the checks met at one class: the class, its methodDict
 * slot and, when that is a dictionary that was probed (readable), its array
 * and tally */
typedef struct {
	sqInt klass;
	sqInt dict;
	sqInt array;
	sqInt tally;
	int readable;
} upLevel;

/* Where a probe of a lookup stopped at the selector: the key and the value
 * at that index */
typedef struct {
	int level;
	sqInt index;
	sqInt key;
	sqInt value;
} upFound;

/* A lookup of the checks from the class start: status 1 (every selector
 * reaches its method), 0 (not, or longer than UP_PATH_LEVELS),
 * UP_LOOKUP_STALE (not, at the anchor or above), UP_LOOKUP_UNKNOWN (a
 * forwarder or an object that is not a behavior on the way); the levels
 * walked, up to the one where every selector was found or where the lookup
 * failed; where the selectors were found (and where the failing probe
 * stopped); endLink, nil when the lookup failed because the last level has
 * no superclass, else 0.  start is 0 when the lookup is not kept
 * (UP_LOOKUP_UNKNOWN). */
#define UP_PATH_LEVELS 64

typedef struct {
	sqInt start;
	sqInt endLink;
	int status;
	int length;
	int lowest;	/* the lowest level where a selector was found */
	int foundCount;
	upLevel level[UP_PATH_LEVELS];
	upFound found[UP_LOOKUP_MAX_CHECKS + 1];
} upPath;

/* Whether path still holds what its levels held.  A forwarder's first slot
 * is its target: a class made a forwarder (the class builder's
 * becomeForward:) no longer has its superclass there, nor a dictionary its
 * tally, so only the last class's header is read. */
static int
pathHolds(const upPath *path, sqInt nilObj)
{
	const upLevel *level, *last;
	const upFound *found;
	int index;

	last = &path->level[path->length - 1];
	for (level = path->level; level < last; level++) {
		if (UP_SLOT(level->klass, 1) != level->dict || UP_SLOT(level->klass, 0) != level[1].klass
		 || (level->readable && (UP_SLOT(level->dict, 0) != level->tally || UP_SLOT(level->dict, 1) != level->array))) {
			return 0;
		}
	}
	if (UP_IS_FORWARDER(last->klass) || UP_SLOT(last->klass, 1) != last->dict
	 || (last->readable && (UP_SLOT(last->dict, 0) != last->tally || UP_SLOT(last->dict, 1) != last->array))
	 || (path->endLink && UP_SLOT(last->klass, 0) != path->endLink)) {
		return 0;
	}
	for (index = 0; index < path->foundCount; index++) {
		found = &path->found[index];
		level = &path->level[found->level];
		if (UP_IS_FORWARDER(level->array)
		 || UP_SLOT(level->dict, 2 + found->index) != found->key || UP_SLOT(level->array, found->index) != found->value) {
			return 0;
		}
	}
	return 1;
}

static void
addFound(upPath *path, const upDictionary *d, sqInt index)
{
	upFound *found = &path->found[path->foundCount++];

	found->level = path->length;
	found->index = index;
	found->key = UP_SLOT(d->dict, 2 + index);
	found->value = UP_SLOT(d->array, index);
}

/* The VM's lookup of every selector of checks from klass, into path (see
 * upPath); its status.  A failure at anchor or above it is
 * UP_LOOKUP_STALE. */
static int
walkLookup(sqInt klass, const upChecks *checks, sqInt dictClass, sqInt anchor, uint32_t arrayIndex, sqInt nilObj,
	upPath *path)
{
	upDictionary d;
	upLevel *level;
	unsigned resolved, all;
	sqInt index, value, start, values[UP_LOOKUP_MAX_CHECKS], indexes[UP_LOOKUP_MAX_CHECKS];
	int check, answer, ready, status, seenAnchor, answers[UP_LOOKUP_MAX_CHECKS];

	all = (1u << checks->count) - 1;
	resolved = 0;
	start = klass;
	seenAnchor = 0;
	path->start = 0;
	path->endLink = 0;
	path->length = 0;
	path->lowest = UP_PATH_LEVELS;
	path->foundCount = 0;
	for (;;) {
		if (path->length >= UP_PATH_LEVELS) {
			/* kept as a failure while its levels hold: the selectors not
			   found in them are not found within UP_PATH_LEVELS levels,
			   whatever the classes after them */
			status = 0;
			break;
		}
		/* a forwarder is not behavior-shaped */
		if (!isBehaviorShaped(klass)) {
			status = UP_LOOKUP_UNKNOWN;
			break;
		}
		seenAnchor |= klass == anchor;
		level = &path->level[path->length];
		level->klass = klass;
		level->dict = UP_SLOT(klass, 1);
		level->readable = 0;
		/* a nil methodDict: the VM would send cannotInterpret: */
		if ((ready = prepareDictionary(level->dict, dictClass, arrayIndex, nilObj, 1, &d)) != 1) {
			path->length++;
			status = ready == UP_LOOKUP_FORWARDER ? UP_LOOKUP_UNKNOWN : seenAnchor ? UP_LOOKUP_STALE : 0;
			break;
		}
		level->readable = 1;
		level->array = d.array;
		level->tally = UP_SLOT(d.dict, 0);
		probeChecks(&d, checks, all & ~resolved, nilObj, answers, values, indexes);
		for (check = 0; check < checks->count; check++) {
			if (resolved & (1u << check)) {
				continue;
			}
			answer = answers[check];
			value = values[check];
			index = indexes[check];
			if (answer == 1 && value == checks->method[check]) {
				addFound(path, &d, index);
				resolved |= 1u << check;
				if (path->lowest > path->length) {
					path->lowest = path->length;
				}
			} else if (answer != 0) {
				/* another method, a nil one, a forwarder or a full table */
				if (index >= 0) {
					addFound(path, &d, index);
				}
				path->length++;
				status = index == -1 ? UP_LOOKUP_UNKNOWN : seenAnchor ? UP_LOOKUP_STALE : 0;
				goto done;
			}
		}
		path->length++;
		if (resolved == all) {
			status = 1;
			break;
		}
		if ((klass = UP_SLOT(klass, 0)) == nilObj) {
			path->endLink = nilObj;
			status = seenAnchor ? UP_LOOKUP_STALE : 0;
			break;
		}
	}
done:
	path->status = status;
	if (status != UP_LOOKUP_UNKNOWN) {
		path->start = start;
	}
	return status;
}

/* The status of the lookup of checks from klass: the one kept in path when
 * it still holds, else walked now into path */
static int
lookupKept(upPath *path, sqInt klass, const upChecks *checks, sqInt dictClass, sqInt anchor, uint32_t arrayIndex,
	sqInt nilObj)
{
	if (path->start == klass && pathHolds(path, nilObj)) {
		return path->status;
	}
	return walkLookup(klass, checks, dictClass, anchor, arrayIndex, nilObj, path);
}

#define UP_PATH_SLOT(oop, size) ((((uint64_t)(oop) >> 3) * 0x9E3779B97F4A7C15ULL >> 32) & ((size) - 1))

/* The checks of one primitive, read from the checks Array, and the lookups
 * kept from call to call: of dictionaryPairs from dictionaryClass, of
 * selectorPairs from the classes of the selectors.  They are used again only
 * while no garbage collection moved objects (statNumGCs) and the checks are
 * the same Array. */
#define UP_SELECTOR_PATHS 4

typedef struct {
	sqInt checksArray;
	sqInt gcs;
	sqInt dictClass;
	sqInt anchor;
	upChecks behaviorChecks;
	upChecks dictChecks;
	upChecks selectorChecks;
	int usable;
	upPath dictPath;
	upPath selectorPath[UP_SELECTOR_PATHS];
} upKept;

/* The checks Array { dictionaryClass. anchor. behaviorPairs. dictionaryPairs.
 * selectorPairs }: 1, or 0 for an argument of the wrong kind (dictionaryClass
 * must be a class whose instances are indexable pointers with at least 2
 * named slots); kept->usable is 0 when the probe cannot stand for Pharo's
 * code (a selector without a hash) */
static int
readLookupChecks(sqInt checksArray, upKept *kept)
{
	sqInt format;

	kept->usable = 1;
	if (UP_IS_IMMEDIATE(checksArray) || interpreterProxy->fetchClassOf(checksArray) != interpreterProxy->classArray()
	 || interpreterProxy->slotSizeOf(checksArray) != 5) {
		return 0;
	}
	kept->dictClass = interpreterProxy->fetchPointerofObject(0, checksArray);
	kept->anchor = interpreterProxy->fetchPointerofObject(1, checksArray);
	if (!isBehaviorShaped(kept->dictClass) || UP_IS_IMMEDIATE(kept->anchor)) {
		return 0;
	}
	/* the format of a class: instSpec << 16 + the number of named slots */
	format = UP_SLOT(kept->dictClass, 2);
	if (!interpreterProxy->isIntegerObject(format)
	 || ((interpreterProxy->integerValueOf(format) >> 16) & 0x1F) != UP_FORMAT_INDEXABLE_WITH_SLOTS
	 || (interpreterProxy->integerValueOf(format) & 0xFFFF) < 2) {
		return 0;
	}
	return readChecks(interpreterProxy->fetchPointerofObject(2, checksArray), &kept->behaviorChecks, &kept->usable)
	    && readChecks(interpreterProxy->fetchPointerofObject(3, checksArray), &kept->dictChecks, &kept->usable)
	    && readChecks(interpreterProxy->fetchPointerofObject(4, checksArray), &kept->selectorChecks, &kept->usable);
}

/* kept, for checksArray: 1, or 0 for checks of the wrong kind.  The kept
 * lookups, and the count paths, are forgotten after a garbage collection or
 * for other checks. */
static int
refreshKept(upKept *kept, sqInt checksArray, upPath *paths, int count)
{
	sqInt gcs = interpreterProxy->statNumGCs();
	int index;

	if (checksArray == kept->checksArray && gcs == kept->gcs) {
		return 1;
	}
	kept->checksArray = 0;
	kept->dictPath.start = 0;
	for (index = 0; index < UP_SELECTOR_PATHS; index++) {
		kept->selectorPath[index].start = 0;
	}
	for (index = 0; index < count; index++) {
		paths[index].start = 0;
	}
	if (!readLookupChecks(checksArray, kept)) {
		return 0;
	}
	kept->checksArray = checksArray;
	kept->gcs = gcs;
	return 1;
}

/* The status of the lookups of the dictionaries' checks and of the
 * selector's: 1 when both reach their methods; UP_LOOKUP_STALE when the
 * dictionaries' do not (they would not for any behavior); else 0 or
 * UP_LOOKUP_UNKNOWN (a forwarder on the way) */
static int
dictionaryAndSelectorReach(upKept *kept, sqInt selector, uint32_t arrayIndex, sqInt nilObj)
{
	sqInt klass;
	int status;

	status = lookupKept(&kept->dictPath, kept->dictClass, &kept->dictChecks, kept->dictClass, kept->dictClass,
		arrayIndex, nilObj);
	if (status != 1) {
		return status == UP_LOOKUP_UNKNOWN ? UP_LOOKUP_UNKNOWN : UP_LOOKUP_STALE;
	}
	klass = interpreterProxy->fetchClassOf(selector);
	return lookupKept(&kept->selectorPath[UP_PATH_SLOT(klass, UP_SELECTOR_PATHS)], klass, &kept->selectorChecks,
		kept->dictClass, 0, arrayIndex, nilObj);
}

/* primitive_canunderstand keeps, from call to call, the lookups of the
 * behavior checks it walked: for each class, the path of classes up to the
 * one where every selector was found (or the lookup failed), and what each
 * level held (its superclass, its methodDict, that dictionary's array and
 * tally, and where the selectors were found, with their methods).  A path
 * is used again only when every level still holds the same.
 * MethodDictionary's at:put: of a new key changes the tally, its removeKey:
 * puts a copy of the array, its growth a new dictionary (becomeForward:),
 * and Behavior>>methodDict: and superclass changes the slots: these are
 * seen.  A key stored into a dictionary with basicAt:put:, leaving the tally
 * and the array as they were, is not, nor a key there made a forwarder to
 * another one (becomeForward:); nor is a superclass set by
 * basicSuperclass: while the VM's method cache still holds the lookups of
 * the class before it (docs/UtilsPlugin.md). */
#define UP_PATH_CACHE 64

static upKept canKept;
static upPath canPaths[UP_PATH_CACHE];

/* What a status of a lookup of the behavior checks answers: 0 (go on: the
 * lookup reaches the methods), UP_LOOKUP_STALE, UP_LOOKUP_FAILS (it does
 * not, for this behavior) or UP_LOOKUP_UNKNOWN */
static int
behaviorAnswer(int status)
{
	return status == 1 ? 0 : status == 0 ? UP_LOOKUP_FAILS : status;
}

/* VMPrimitiveOverrides class>>primCanUnderstand: selector in: aBehavior
 * checks: checks: true or false, as Pharo's Behavior>>canUnderstand:
 * answers (aBehavior or a superclass has selector in its method
 * dictionary), nil, 1 (nil, because of aBehavior and its superclasses), or 0
 * when the checks hold for no behavior */
EXPORT(sqInt)
primitive_canunderstand(void)
{
	sqInt selector, behavior, nilObj, value, depth, klass;
	upPath *path;
	uint32_t hash, arrayIndex;
	int found, status, onPath, base;

	if (interpreterProxy->methodArgumentCount() != 3) {
		return fail(PrimErrBadNumArgs);
	}
	selector = interpreterProxy->stackValue(2);
	behavior = interpreterProxy->stackValue(1);
	nilObj = interpreterProxy->nilObject();
	arrayIndex = UP_HASH(interpreterProxy->classArray());
	if (!refreshKept(&canKept, interpreterProxy->stackValue(0), canPaths, UP_PATH_CACHE)) {
		return fail(PrimErrBadArgument);
	}
	found = UP_LOOKUP_UNKNOWN;
	/* a receiver that is not a behavior (nil too: Pharo's code sends it
	   classAndMethodFor:do:ifAbsent:) is Pharo's code's */
	if (canKept.usable && (hash = selectorHash(selector)) != 0 && behavior != nilObj && isBehaviorShaped(behavior)) {
		/* the lookup from the receiver's class first: when it does not reach
		   the methods (a class side that overrides one), nothing else is read */
		klass = interpreterProxy->fetchClassOf(behavior);
		path = &canPaths[UP_PATH_SLOT(klass, UP_PATH_CACHE)];
		found = behaviorAnswer(
			lookupKept(path, klass, &canKept.behaviorChecks, canKept.dictClass, canKept.anchor, arrayIndex, nilObj));
		if (found == 0) {
			status = dictionaryAndSelectorReach(&canKept, selector, arrayIndex, nilObj);
			found = status == 1 ? 0 : status == UP_LOOKUP_STALE ? UP_LOOKUP_STALE : UP_LOOKUP_UNKNOWN;
		}
		base = 0;
		for (depth = 0; found == 0 && behavior != nilObj; depth++) {
			if (!isBehaviorShaped(behavior) || depth >= UP_LOOKUP_MAX_DEPTH) {
				found = UP_LOOKUP_UNKNOWN;
				break;
			}
			/* the class of a superclass is, as a rule, the next level of the
			   path of the class of its subclass, already checked */
			klass = interpreterProxy->fetchClassOf(behavior);
			onPath = depth - base < path->length && depth - base <= path->lowest && path->level[depth - base].klass == klass;
			if (!onPath) {
				path = &canPaths[UP_PATH_SLOT(klass, UP_PATH_CACHE)];
				status = lookupKept(path, klass, &canKept.behaviorChecks, canKept.dictClass, canKept.anchor,
					arrayIndex, nilObj);
				if (status != 1) {
					found = behaviorAnswer(status);
					break;
				}
				/* the levels of this path are counted from depth */
				base = (int)depth;
			}
			found = lookupInDictionary(UP_SLOT(behavior, 1), selector, hash, canKept.dictClass, arrayIndex, nilObj, &value);
			/* a forwarder is not behavior-shaped: the loop then answers nil */
			behavior = UP_SLOT(behavior, 0);
		}
	}
	return interpreterProxy->methodReturnValue(
		found == UP_LOOKUP_STALE ? interpreterProxy->integerObjectOf(0)
		: found == UP_LOOKUP_FAILS ? interpreterProxy->integerObjectOf(1)
		: found == UP_LOOKUP_UNKNOWN ? nilObj
		: found ? interpreterProxy->trueObject() : interpreterProxy->falseObject());
}

/* primitive_implementors keeps, during a call, the classes whose lookup of
 * the behavior checks it walked in a set (open addressing, no deletion; no
 * object moves during a primitive): those whose lookup reaches the methods
 * (good) and some whose lookup does not.  An entry belongs to the set when
 * its stamp is the set's: each call takes a new stamp, which empties it.
 * The table grows, and is kept for the next calls. */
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

static upKept implementorsKept;
static upClassSet implementorsSet;
static sqInt *implementorsSelected;
static size_t implementorsCapacity;

/* Empties set for a new call: 1, or 0 when there is no memory */
static int
classSetBegin(upClassSet *set)
{
	if (!set->table) {
		if (!(set->table = calloc(256, sizeof *set->table))) {
			return 0;
		}
		set->mask = 255;
		set->stamp = 0;
	}
	if (++set->stamp == 0) {
		memset(set->table, 0, (set->mask + 1) * sizeof *set->table);
		set->stamp = 1;
	}
	set->count = 0;
	return 1;
}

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
 * method: 1, 0, UP_LOOKUP_STALE when it fails at anchor or above it, or
 * UP_LOOKUP_UNKNOWN when a forwarder is on the way (a superclass, a
 * dictionary, its array, a key or a value) or the set has no room for the
 * classes walked.  The
 * classes known to be good stop the walk; those found good or not join the
 * set: a class on the path is good when every selector is found at its
 * level or above. */
static int
checkLookup(sqInt klass, const upChecks *checks, sqInt dictClass, sqInt anchor, uint32_t arrayIndex, sqInt nilObj,
	upClassSet *set)
{
	sqInt path[UP_LOOKUP_MAX_DEPTH];
	sqInt start, value, probe, values[UP_LOOKUP_MAX_CHECKS], probes[UP_LOOKUP_MAX_CHECKS];
	upDictionary d;
	upClassEntry *entry;
	size_t depth, top, step;
	unsigned resolved, all;
	int index, found, ready, seenAnchor, answers[UP_LOOKUP_MAX_CHECKS];

	all = (1u << checks->count) - 1;
	start = klass;
	resolved = 0;
	depth = 0;
	seenAnchor = 0;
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
		/* a superclass that is a forwarder (the classes are behaviors) */
		if (!isBehaviorShaped(klass)) {
			return UP_LOOKUP_UNKNOWN;
		}
		seenAnchor |= klass == anchor;
		if (depth >= UP_LOOKUP_MAX_DEPTH) {
			goto bad;
		}
		/* a nil methodDict: the VM would send cannotInterpret: */
		if ((ready = prepareDictionary(UP_SLOT(klass, 1), dictClass, arrayIndex, nilObj, 1, &d)) != 1) {
			if (ready == UP_LOOKUP_FORWARDER) {
				return UP_LOOKUP_UNKNOWN;
			}
			goto bad;
		}
		path[depth] = klass;
		probeChecks(&d, checks, all & ~resolved, nilObj, answers, values, probes);
		for (index = 0; index < checks->count; index++) {
			if (resolved & (1u << index)) {
				continue;
			}
			found = answers[index];
			value = values[index];
			probe = probes[index];
			if (found == UP_LOOKUP_UNKNOWN && probe == -1) {
				return UP_LOOKUP_UNKNOWN;
			}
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
	if (seenAnchor) {
		return UP_LOOKUP_STALE;
	}
	/* only the class the walk started from is known to be bad (no room:
	   it is walked again next time) */
	classSetAdd(set, start, 0);
	return 0;
}

/* VMPrimitiveOverrides class>>primImplementorsOf: selector in: behaviors
 * from: start to: stop checks: checks: a new Array, in the order of the
 * elements start to stop of the Array behaviors, of those whose method
 * dictionary has selector, as [ :class | class includesSelector: selector ]
 * selects them, up to the first element the image must ask (one that is not
 * a behavior, whose class's lookup of the checks does not reach the
 * methods, or whose dictionary the probe cannot read), whose index (a
 * SmallInteger, from 1) is then the last element of the answer.  nil when
 * the probe cannot stand for Pharo's code at all (the selector, the lookup
 * from its class) or memory is short; 0 when the checks hold for no
 * behavior. */
EXPORT(sqInt)
primitive_implementors(void)
{
	sqInt selector, behaviors, startOop, stopOop, nilObj, result, *grown;
	sqInt start, stop, count, index, behavior, value, asked;
	uint32_t hash, arrayIndex;
	int found, status;

	if (interpreterProxy->methodArgumentCount() != 5) {
		return fail(PrimErrBadNumArgs);
	}
	selector = interpreterProxy->stackValue(4);
	behaviors = interpreterProxy->stackValue(3);
	startOop = interpreterProxy->stackValue(2);
	stopOop = interpreterProxy->stackValue(1);
	if (interpreterProxy->isImmediate(behaviors) || interpreterProxy->fetchClassOf(behaviors) != interpreterProxy->classArray()
	 || !interpreterProxy->isIntegerObject(startOop) || !interpreterProxy->isIntegerObject(stopOop)) {
		return fail(PrimErrBadArgument);
	}
	start = interpreterProxy->integerValueOf(startOop);
	stop = interpreterProxy->integerValueOf(stopOop);
	if (start < 1 || stop > interpreterProxy->slotSizeOf(behaviors) || start > stop + 1) {
		return fail(PrimErrBadArgument);
	}
	if (!refreshKept(&implementorsKept, interpreterProxy->stackValue(0), NULL, 0)) {
		return fail(PrimErrBadArgument);
	}
	nilObj = interpreterProxy->nilObject();
	arrayIndex = UP_HASH(interpreterProxy->classArray());
	if (!implementorsKept.usable || (hash = selectorHash(selector)) == 0) {
		return interpreterProxy->methodReturnValue(nilObj);
	}
	status = dictionaryAndSelectorReach(&implementorsKept, selector, arrayIndex, nilObj);
	if (status != 1) {
		return interpreterProxy->methodReturnValue(status == UP_LOOKUP_STALE ? interpreterProxy->integerObjectOf(0) : nilObj);
	}
	if (!classSetBegin(&implementorsSet)) {
		return interpreterProxy->methodReturnValue(nilObj);
	}
	count = 0;
	asked = 0;
	for (index = start - 1; index < stop; index++) {
		behavior = interpreterProxy->fetchPointerofObject(index, behaviors);
		found = UP_LOOKUP_UNKNOWN;
		if (isBehaviorShaped(behavior)) {
			switch (checkLookup(interpreterProxy->fetchClassOf(behavior), &implementorsKept.behaviorChecks,
			                    implementorsKept.dictClass, implementorsKept.anchor, arrayIndex, nilObj, &implementorsSet)) {
			case 1:
				/* then behavior includesSelector: selector, as that method reads it */
				found = lookupInDictionary(UP_SLOT(behavior, 1), selector, hash, implementorsKept.dictClass, arrayIndex,
					nilObj, &value);
				break;
			case 0:
				break;
			case UP_LOOKUP_STALE:
				return interpreterProxy->methodReturnValue(interpreterProxy->integerObjectOf(0));
			default:
				/* a forwarder on the way, or no memory for the set: Pharo's
				   code for the elements left */
				return interpreterProxy->methodReturnValue(nilObj);
			}
		}
		if (found == UP_LOOKUP_UNKNOWN) {
			asked = index + 1;
			break;
		}
		if (found) {
			if ((size_t)count == implementorsCapacity) {
				if (!(grown = realloc(implementorsSelected, (implementorsCapacity * 2 + 64) * sizeof *grown))) {
					return interpreterProxy->methodReturnValue(nilObj);
				}
				implementorsSelected = grown;
				implementorsCapacity = implementorsCapacity * 2 + 64;
			}
			implementorsSelected[count++] = index;
		}
	}
	if (!(result = instantiate(interpreterProxy->classArray(), count + (asked != 0)))) {
		return 0;
	}
	behaviors = interpreterProxy->stackValue(3);
	for (index = 0; index < count; index++) {
		interpreterProxy->storePointerofObjectwithValue(index, result,
			interpreterProxy->fetchPointerofObject(implementorsSelected[index], behaviors));
	}
	if (asked) {
		interpreterProxy->storePointerofObjectwithValue(count, result, interpreterProxy->integerObjectOf(asked));
	}
	return interpreterProxy->methodReturnValue(result);
}


/*** primitive_sha256 ***/

/*	VMPrimitiveOverrides class>>primSHA256: state bytes: bytes from: start to: stop
	<primitive: 'primitive_sha256' module: 'UtilsPlugin'>
	Run the compression function of SHA-256 (up_sha256_blocks) on the
	bytes start .. stop (1-based) of bytes, (stop - start + 1) / 64 blocks
	of 64 bytes, and update state, the hash values H0 .. H7, in place.
	Answer state.  The receiver is not used.  bytes is any object of bytes
	(a ByteArray, a ByteString), read-only or not, but not a
	CompiledMethod.  Fail with #'bad argument' unless state is an object of
	8 32-bit words (a WordArray), bytes an object of bytes (not a
	CompiledMethod), start and stop SmallIntegers with 1 <= start
	and start - 1 <= stop <= the size of bytes, and stop - start + 1 a
	multiple of 64; with #'no modification' when state is read-only.
	Nothing is written before every check has passed. */
EXPORT(sqInt)
primitive_sha256(void)
{
	sqInt state, bytes, startOop, stopOop, start, stop;
	const unsigned char *data;

	if (interpreterProxy->methodArgumentCount() != 4) {
		return fail(PrimErrBadNumArgs);
	}
	state = interpreterProxy->stackValue(3);
	bytes = interpreterProxy->stackValue(2);
	startOop = interpreterProxy->stackValue(1);
	stopOop = interpreterProxy->stackValue(0);
	if (interpreterProxy->isImmediate(state) || !interpreterProxy->isWords(state)
	 || interpreterProxy->stSizeOf(state) != 8
	 || !(data = bytesOf(bytes))
	 || !interpreterProxy->isIntegerObject(startOop) || !interpreterProxy->isIntegerObject(stopOop)) {
		return fail(PrimErrBadArgument);
	}
	start = interpreterProxy->integerValueOf(startOop);
	stop = interpreterProxy->integerValueOf(stopOop);
	if (start < 1 || stop < start - 1 || stop > interpreterProxy->byteSizeOf(bytes)
	 || (stop - start + 1) % 64 != 0) {
		return fail(PrimErrBadArgument);
	}
	if (interpreterProxy->isOopImmutable(state)) {
		return fail(PrimErrNoModification);
	}
	up_sha256_blocks((uint32_t *)interpreterProxy->firstIndexableField(state),
		data + (start - 1),
		(size_t)((stop - start + 1) / 64));
	return interpreterProxy->methodReturnValue(state);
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
	{(void*)_m, "primitive_sha256\000\000", (void*)primitive_sha256},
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
EXPORT(signed char) primitive_sha256AccessorDepth = 0;
EXPORT(signed char) primitive_splitmix64_fillAccessorDepth = 0;
EXPORT(signed char) primitive_splitmix64_nextAccessorDepth = 0;
EXPORT(signed char) primitive_splitmix64_nextfloatAccessorDepth = 0;
EXPORT(signed char) primitive_strtok_rAccessorDepth = 0;

#endif /* ifdef SQUEAK_BUILTIN_PLUGIN */
