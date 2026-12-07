/* fakevm.c -- a stand-in for the VM, for the kit's glue tests: see
 * fakevm.h.  Only the functions of the proxy the glue and the test plugin
 * may call are real; a few that they must never call (pop, push,
 * signalSemaphoreWithIndex, signed64BitIntegerFor, methodReturnInteger)
 * record a protocol error; the rest are NULL. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fakevm.h"
#include "../src/core/cbkCore.h"

#define MAGIC 0x4b697446u	/* "FtiK" */
#define SMALLINTEGER_MAX ((((sqInt)1) << 60) - 1)
#define SMALLINTEGER_MIN (-(((sqInt)1) << 60))

typedef struct Obj {
	uint32_t magic;
	int format;		/* 0, 1, 2, 7, 10, 16 */
	int immutable;
	sqInt cls;
	size_t size;		/* slots, words or bytes */
	sqInt *slots;
	unsigned char *bytes;
	const char *name;	/* of a class */
	int instFormat;		/* of a class: the format of its instances */
	size_t fixed;		/* of a class: the fixed slots of its instances */
} Obj;

sqInt fakeNil, fakeTrue, fakeFalse;
sqInt fakeArray, fakeByteString, fakeByteSymbol, fakeWideString, fakeWideSymbol, fakeByteArray;
sqInt fakeWordArray, fakeFloat, fakeLargePositiveInteger, fakeLargeNegativeInteger, fakeOpClass, fakeFraction;
static sqInt fakeSmallInteger, fakeCharacter, fakeSmallFloat, fakeUndefined, fakeBoolean;

static struct VirtualMachine proxy;
static Obj **objects;			/* every object made (reachable: no leak report) */
static size_t objectCount, objectCapacity;
static double *smallFloats;
static size_t smallFloatCount, smallFloatCapacity;

static sqInt stack[32];
static int stackArgs;
static int inCall;
static sqInt primFailCode;
static FakeAnswer current;
static long budget = -1;

static int violations, protocolErrors;
static char lastViolation[128], lastError[256];

static void
protocolError(const char *format, ...)
{
	va_list args;

	if (protocolErrors++ == 0) {
		va_start(args, format);
		vsnprintf(lastError, sizeof lastError, format, args);
		va_end(args);
	}
}

int fake_violations(void) { return violations; }
const char *fake_last_violation(void) { return lastViolation; }
int fake_protocol_errors(void) { return protocolErrors; }
const char *fake_last_error(void) { return lastError; }

/* The kit-stack rule: allowed is whether the function may run there */
static void
kit(const char *name, int allowed)
{
	if (!allowed && cbk_core_on_kit_stack()) {
		violations++;
		snprintf(lastViolation, sizeof lastViolation, "%s", name);
	}
}

static int
isImmediate(sqInt oop)
{
	return (oop & 7) != 0;
}

static Obj *
objectOf(sqInt oop, const char *who)
{
	Obj *o = (Obj *)oop;

	if (!oop || isImmediate(oop) || o->magic != MAGIC) {
		protocolError("%s: %#llx is not an object", who, (unsigned long long)oop);
		return NULL;
	}
	return o;
}

static Obj *
bodyOf(sqInt oop, const char *who)
{
	Obj *o = objectOf(oop, who);

	if (o && o->format == 7) {
		protocolError("%s of a forwarder", who);
		return NULL;
	}
	return o;
}

static size_t
unitBytes(int format)
{
	return format == 10 ? 4 : format == 16 ? 1 : sizeof(sqInt);
}

static Obj *
newObject(sqInt cls, int format, size_t size)
{
	Obj *o = calloc(1, sizeof *o);
	size_t i;

	if (!o) {
		fprintf(stderr, "fakevm: out of memory\n");
		exit(2);
	}
	o->magic = MAGIC;
	o->format = format;
	o->cls = cls;
	o->size = size;
	if (format == 1 || format == 2) {
		o->slots = malloc((size ? size : 1) * sizeof(sqInt));
		for (i = 0; i < size; i++) {
			o->slots[i] = fakeNil;
		}
	} else if (format >= 10) {
		o->bytes = calloc(1, size ? size * unitBytes(format) : 1);
	}
	if (objectCount == objectCapacity) {
		objectCapacity = objectCapacity ? 2 * objectCapacity : 1024;
		objects = realloc(objects, objectCapacity * sizeof *objects);
		if (!objects) {
			fprintf(stderr, "fakevm: out of memory\n");
			exit(2);
		}
	}
	objects[objectCount++] = o;	/* (never freed: a test process is short) */
	return o;
}

static sqInt
newClass(const char *name, int instFormat, size_t fixed)
{
	Obj *c = newObject(0, 1, 3);

	c->name = name;
	c->instFormat = instFormat;
	c->fixed = fixed;
	return (sqInt)c;
}


/*** Immediates and helpers ***/

sqInt fake_int(sqInt value) { return (sqInt)(((usqInt)value << 3) | 1); }
int fake_is_int(sqInt oop) { return (oop & 7) == 1; }
sqInt fake_int_value(sqInt oop) { return oop >> 3; }
sqInt fake_character(uint32_t code) { return (sqInt)(((usqInt)code << 3) | 2); }

static int
isSmallFloatValue(double d)
{
	uint64_t raw = 0, exponent;

	memcpy(&raw, &d, sizeof raw);
	exponent = (raw >> 52) & 0x7FF;
	return exponent > 896
		? exponent <= 0xFF + 896
		: (raw & ((UINT64_C(1) << 52) - 1)) == 0
			? exponent == 0
			: exponent == 896;
}

sqInt
fake_small_float(double d)
{
	if (smallFloatCount == smallFloatCapacity) {
		smallFloatCapacity = smallFloatCapacity ? 2 * smallFloatCapacity : 256;
		smallFloats = realloc(smallFloats, smallFloatCapacity * sizeof(double));
	}
	smallFloats[smallFloatCount] = d;
	return (sqInt)((smallFloatCount++ << 3) | 4);
}

sqInt
fake_new(sqInt cls, size_t size)
{
	Obj *c = objectOf(cls, "fake_new");

	return (sqInt)newObject(cls, c->instFormat, c->instFormat == 1 ? c->fixed : size);
}

sqInt
fake_bytes(sqInt cls, const void *bytes, size_t n)
{
	sqInt o = fake_new(cls, n);

	if (n) {
		memcpy(((Obj *)o)->bytes, bytes, n);
	}
	return o;
}

sqInt
fake_words(sqInt cls, const uint32_t *words, size_t n)
{
	sqInt o = fake_new(cls, n);

	if (n) {
		memcpy(((Obj *)o)->bytes, words, n * 4);
	}
	return o;
}

sqInt
fake_array(const sqInt *oops, size_t n)
{
	sqInt o = fake_new(fakeArray, n);

	if (n) {
		memcpy(((Obj *)o)->slots, oops, n * sizeof(sqInt));
	}
	return o;
}

sqInt
fake_boxed_float(double d)
{
	sqInt o = fake_new(fakeFloat, 2);

	memcpy(((Obj *)o)->bytes, &d, 8);
	return o;
}

sqInt
fake_large(uint64_t magnitude, int negative, size_t bytes)
{
	sqInt o = fake_new(negative ? fakeLargeNegativeInteger : fakeLargePositiveInteger, bytes);
	size_t k;

	for (k = 0; k < bytes && k < 8; k++) {
		((Obj *)o)->bytes[k] = (unsigned char)(magnitude >> (8 * k));
	}
	if (bytes > 8) {
		((Obj *)o)->bytes[bytes - 1] = 1;	/* above int64 */
	}
	return o;
}

sqInt
fake_forwarder(void)
{
	return (sqInt)newObject(0, 7, 0);
}

sqInt
fake_op(void)
{
	sqInt op = fake_new(fakeOpClass, 0);

	fake_set_slot(op, 0, fake_int(0));
	fake_set_slot(op, 5, fake_int(0));
	fake_set_slot(op, 7, fake_int(0));
	fake_set_slot(op, 8, fake_new(fakeWideString, 0));
	return op;
}

int
fake_is_object(sqInt oop)
{
	return oop && !isImmediate(oop) && ((Obj *)oop)->magic == MAGIC;
}

sqInt
fake_class_of(sqInt oop)
{
	switch (oop & 7) {
	case 1: return fakeSmallInteger;
	case 2: return fakeCharacter;
	case 4: return fakeSmallFloat;
	default: return objectOf(oop, "fake_class_of") ? ((Obj *)oop)->cls : 0;
	}
}

const char *
fake_class_name(sqInt cls)
{
	return cls ? ((Obj *)cls)->name : "(forwarder)";
}

size_t fake_size(sqInt oop) { return ((Obj *)oop)->size; }
void *fake_body(sqInt oop) { Obj *o = (Obj *)oop; return o->slots ? (void *)o->slots : (void *)o->bytes; }
sqInt fake_slot(sqInt oop, size_t i) { Obj *o = (Obj *)oop; return i < o->size && o->slots ? o->slots[i] : fakeNil; }

void
fake_set_slot(sqInt oop, size_t i, sqInt value)
{
	Obj *o = (Obj *)oop;

	if (i < o->size && o->slots) {
		o->slots[i] = value;
	}
}

void fake_set_immutable(sqInt oop, int immutable) { ((Obj *)oop)->immutable = immutable; }

int
fake_is_float(sqInt oop)
{
	return (oop & 7) == 4 || (fake_is_object(oop) && ((Obj *)oop)->cls == fakeFloat);
}

double
fake_float_value(sqInt oop)
{
	double d = 0;

	if ((oop & 7) == 4) {
		return smallFloats[(size_t)oop >> 3];
	}
	memcpy(&d, ((Obj *)oop)->bytes, 8);
	return d;
}

int
fake_int64(sqInt oop, int64_t *v)
{
	Obj *o;
	uint64_t m = 0;
	size_t k;

	if (fake_is_int(oop)) {
		*v = fake_int_value(oop);
		return 1;
	}
	if (!fake_is_object(oop)) {
		return 0;
	}
	o = (Obj *)oop;
	if (o->cls != fakeLargePositiveInteger && o->cls != fakeLargeNegativeInteger) {
		return 0;
	}
	for (k = 0; k < o->size; k++) {
		if (k >= 8) {
			if (o->bytes[k]) {
				return 0;
			}
		} else {
			m |= (uint64_t)o->bytes[k] << (8 * k);
		}
	}
	*v = o->cls == fakeLargePositiveInteger ? (int64_t)m : (int64_t)(0 - m);
	return 1;
}

void
fake_set_budget(long allowed)
{
	budget = allowed;
}


/*** The proxy ***/

static sqInt p_minorVersion(void) { return VM_PROXY_MINOR; }
static sqInt p_majorVersion(void) { return VM_PROXY_MAJOR; }

static sqInt
p_stackValue(sqInt offset)
{
	kit("stackValue", 0);
	if (!inCall || offset < 0 || offset >= stackArgs) {
		protocolError("stackValue(%ld) outside the call", (long)offset);
		return fakeNil;
	}
	return stack[stackArgs - 1 - offset];
}

static sqInt
p_methodArgumentCount(void)
{
	kit("methodArgumentCount", 0);
	return stackArgs;
}

static sqInt
p_primitiveFailFor(sqInt code)
{
	kit("primitiveFailFor", 1);	/* R-K2 (D-callbacks 4.4): a sink clears the code of a refused allocation */
	if (current.returned) {
		protocolError("primitiveFailFor(%ld) after an answer", (long)code);
	}
	primFailCode = code;
	return 0;
}

static sqInt p_failed(void) { kit("failed", 1); return primFailCode != 0; }
static sqInt p_primitiveFailureCode(void) { kit("primitiveFailureCode", 0); return primFailCode; }

static sqInt
p_methodReturnValue(sqInt oop)
{
	kit("methodReturnValue", 0);
	if (primFailCode) {
		protocolError("methodReturnValue after a failure (%ld)", (long)primFailCode);
	}
	current.returned = 1;
	current.value = oop;
	return 0;
}

static sqInt p_getThisSessionID(void) { return 0x5e55; }

static sqInt
p_isOopImmutable(sqInt oop)
{
	kit("isOopImmutable", 0);
	return !isImmediate(oop) && objectOf(oop, "isOopImmutable") && ((Obj *)oop)->immutable;
}

static int
formatOf(sqInt oop)
{
	return isImmediate(oop) || !objectOf(oop, "format") ? -1 : ((Obj *)oop)->format;
}

static sqInt p_isPointers(sqInt oop) { int f; kit("isPointers", 1); f = formatOf(oop); return f == 1 || f == 2; }
static sqInt p_isBytes(sqInt oop) { kit("isBytes", 1); return formatOf(oop) == 16; }
static sqInt p_isWords(sqInt oop) { kit("isWords", 1); return formatOf(oop) == 10; }
static sqInt p_isWordsOrBytes(sqInt oop) { int f; kit("isWordsOrBytes", 0); f = formatOf(oop); return f == 10 || f == 16; }

static sqInt
p_slotSizeOf(sqInt oop)
{
	Obj *o;

	kit("slotSizeOf", 1);
	if (isImmediate(oop)) {
		return 0;
	}
	o = bodyOf(oop, "slotSizeOf");
	return o ? (sqInt)o->size : 0;
}

static sqInt
p_byteSizeOf(sqInt oop)
{
	Obj *o;

	kit("byteSizeOf", 1);
	if (isImmediate(oop)) {
		return 0;
	}
	o = bodyOf(oop, "byteSizeOf");
	return o ? (sqInt)(o->size * unitBytes(o->format)) : 0;
}

static void *
p_firstIndexableField(sqInt oop)
{
	Obj *o;

	kit("firstIndexableField", 1);
	o = bodyOf(oop, "firstIndexableField");
	if (!o) {
		return NULL;
	}
	return o->format == 2 ? (void *)o->slots : o->format >= 10 ? (void *)o->bytes : NULL;
}

static sqInt
p_fetchPointerofObject(sqInt index, sqInt oop)
{
	Obj *o;

	kit("fetchPointerofObject", 1);
	o = bodyOf(oop, "fetchPointerofObject");
	if (!o || (o->format != 1 && o->format != 2) || index < 0 || (size_t)index >= o->size) {
		protocolError("fetchPointerofObject(%ld) of a %s", (long)index, o ? fake_class_name(o->cls) : "?");
		return fakeNil;
	}
	return o->slots[index];
}

static sqInt
p_storePointerofObjectwithValue(sqInt index, sqInt oop, sqInt value)
{
	Obj *o;

	kit("storePointerofObjectwithValue", 1);
	o = bodyOf(oop, "storePointerofObjectwithValue");
	if (!o || (o->format != 1 && o->format != 2) || index < 0 || (size_t)index >= o->size) {
		protocolError("storePointerofObjectwithValue(%ld)", (long)index);
		return value;
	}
	if (o->immutable) {
		protocolError("a store into an immutable %s", fake_class_name(o->cls));
	}
	if (!isImmediate(value) && !objectOf(value, "store of")) {
		return value;
	}
	o->slots[index] = value;
	return value;
}

static sqInt
p_integerObjectOf(sqInt value)
{
	kit("integerObjectOf", 1);
	if (value > SMALLINTEGER_MAX || value < SMALLINTEGER_MIN) {
		protocolError("integerObjectOf(%lld) outside the SmallIntegers", (long long)value);
	}
	return fake_int(value);
}

static sqInt
p_integerValueOf(sqInt oop)
{
	kit("integerValueOf", 1);
	if (!fake_is_int(oop)) {
		protocolError("integerValueOf of a non-SmallInteger");
	}
	return fake_int_value(oop);
}

static sqInt p_isIntegerObject(sqInt oop) { kit("isIntegerObject", 1); return fake_is_int(oop); }
static sqInt p_nilObject(void) { kit("nilObject", 1); return fakeNil; }
static sqInt p_trueObject(void) { kit("trueObject", 1); return fakeTrue; }
static sqInt p_falseObject(void) { kit("falseObject", 1); return fakeFalse; }
static sqInt p_classArray(void) { kit("classArray", 1); return fakeArray; }
static sqInt p_classString(void) { kit("classString", 1); return fakeByteString; }
static sqInt p_classByteArray(void) { kit("classByteArray", 1); return fakeByteArray; }
static sqInt p_classFloat(void) { kit("classFloat", 1); return fakeFloat; }
static sqInt p_classLargePositiveInteger(void) { kit("classLargePositiveInteger", 1); return fakeLargePositiveInteger; }
static sqInt p_classLargeNegativeInteger(void) { kit("classLargeNegativeInteger", 1); return fakeLargeNegativeInteger; }

static sqInt
p_fetchClassOf(sqInt oop)
{
	kit("fetchClassOf", 1);
	if (!isImmediate(oop) && objectOf(oop, "fetchClassOf") && ((Obj *)oop)->format == 7) {
		protocolError("fetchClassOf of a forwarder");
	}
	return fake_class_of(oop);
}

static sqInt
p_isMemberOf(sqInt oop, char *name)
{
	sqInt cls;

	kit("isMemberOf", 0);
	cls = fake_class_of(oop);
	return cls && strcmp(fake_class_name(cls), name) == 0;
}

static sqInt
p_floatObjectOf(double d)
{
	kit("floatObjectOf", 1);
	if (!isSmallFloatValue(d)) {
		protocolError("floatObjectOf(%g): an eden-only allocation", d);
		return fake_boxed_float(d);
	}
	return fake_small_float(d);
}

static double
p_floatValueOf(sqInt oop)
{
	kit("floatValueOf", 0);
	if (!fake_is_float(oop)) {
		protocolError("floatValueOf of a non-Float");
		return 0;
	}
	return fake_float_value(oop);
}

static sqInt p_isFloatObject(sqInt oop) { kit("isFloatObject", 0); return fake_is_float(oop); }

static sqInt
p_instantiateClassindexableSize(sqInt cls, sqInt size)
{
	Obj *c;

	kit("instantiateClassindexableSize", 1);
	current.allocations++;
	c = objectOf(cls, "instantiateClassindexableSize");
	if (!c || size < 0) {
		primFailCode = PrimErrBadArgument;
		return 0;
	}
	if (budget == 0) {
		primFailCode = PrimErrNoMemory;
		return 0;
	}
	if (budget > 0) {
		budget--;
	}
	if (cls == fakeFloat && size != 2) {
		primFailCode = PrimErrBadReceiver;
		return 0;
	}
	return fake_new(cls, (size_t)size);
}

/* never on any stack */
static sqInt p_pop(sqInt n) { (void)n; protocolError("pop"); return 0; }
static void p_push(sqInt oop) { (void)oop; protocolError("push"); }
static sqInt p_signalSemaphoreWithIndex(sqInt i) { (void)i; protocolError("signalSemaphoreWithIndex"); return 0; }
static sqInt p_signed64BitIntegerFor(sqLong v) { (void)v; protocolError("signed64BitIntegerFor: eden-only"); return 0; }
static sqInt p_methodReturnInteger(sqInt v) { (void)v; protocolError("methodReturnInteger"); return 0; }

struct VirtualMachine *
fake_init(void)
{
	sqInt meta;

	meta = newClass("Metaclass", 1, 3);
	(void)meta;
	fakeUndefined = newClass("UndefinedObject", 0, 0);
	fakeBoolean = newClass("Boolean", 0, 0);
	fakeNil = (sqInt)newObject(fakeUndefined, 0, 0);
	fakeTrue = (sqInt)newObject(fakeBoolean, 0, 0);
	fakeFalse = (sqInt)newObject(fakeBoolean, 0, 0);
	fakeSmallInteger = newClass("SmallInteger", 0, 0);
	fakeCharacter = newClass("Character", 0, 0);
	fakeSmallFloat = newClass("SmallFloat64", 0, 0);
	fakeArray = newClass("Array", 2, 0);
	fakeByteString = newClass("ByteString", 16, 0);
	fakeByteSymbol = newClass("ByteSymbol", 16, 0);
	fakeWideString = newClass("WideString", 10, 0);
	fakeWideSymbol = newClass("WideSymbol", 10, 0);
	fakeByteArray = newClass("ByteArray", 16, 0);
	fakeWordArray = newClass("WordArray", 10, 0);
	fakeFloat = newClass("BoxedFloat64", 10, 0);
	fakeLargePositiveInteger = newClass("LargePositiveInteger", 16, 0);
	fakeLargeNegativeInteger = newClass("LargeNegativeInteger", 16, 0);
	fakeOpClass = newClass("CallbackKitOperation", 1, 11);
	fakeFraction = newClass("Fraction", 1, 2);

	memset(&proxy, 0, sizeof proxy);
	proxy.minorVersion = p_minorVersion;
	proxy.majorVersion = p_majorVersion;
	proxy.pop = p_pop;
	proxy.push = p_push;
	proxy.stackValue = p_stackValue;
	proxy.byteSizeOf = p_byteSizeOf;
	proxy.fetchClassOf = p_fetchClassOf;
	proxy.fetchPointerofObject = p_fetchPointerofObject;
	proxy.firstIndexableField = p_firstIndexableField;
	proxy.methodArgumentCount = p_methodArgumentCount;
	proxy.slotSizeOf = p_slotSizeOf;
	proxy.storePointerofObjectwithValue = p_storePointerofObjectwithValue;
	proxy.isMemberOf = p_isMemberOf;
	proxy.isBytes = p_isBytes;
	proxy.isFloatObject = p_isFloatObject;
	proxy.isIntegerObject = p_isIntegerObject;
	proxy.isPointers = p_isPointers;
	proxy.isWords = p_isWords;
	proxy.isWordsOrBytes = p_isWordsOrBytes;
	proxy.floatObjectOf = p_floatObjectOf;
	proxy.floatValueOf = p_floatValueOf;
	proxy.integerObjectOf = p_integerObjectOf;
	proxy.integerValueOf = p_integerValueOf;
	proxy.falseObject = p_falseObject;
	proxy.nilObject = p_nilObject;
	proxy.trueObject = p_trueObject;
	proxy.classArray = p_classArray;
	proxy.classByteArray = p_classByteArray;
	proxy.classFloat = p_classFloat;
	proxy.classLargePositiveInteger = p_classLargePositiveInteger;
	proxy.classString = p_classString;
	proxy.instantiateClassindexableSize = p_instantiateClassindexableSize;
	proxy.failed = p_failed;
	proxy.signalSemaphoreWithIndex = p_signalSemaphoreWithIndex;
	proxy.classLargeNegativeInteger = p_classLargeNegativeInteger;
	proxy.signed64BitIntegerFor = p_signed64BitIntegerFor;
	proxy.getThisSessionID = p_getThisSessionID;
	proxy.primitiveFailFor = p_primitiveFailFor;
	proxy.isOopImmutable = p_isOopImmutable;
	proxy.methodReturnInteger = p_methodReturnInteger;
	proxy.methodReturnValue = p_methodReturnValue;
	proxy.primitiveFailureCode = p_primitiveFailureCode;
	return &proxy;
}

FakeAnswer
fake_call(sqInt (*primitive)(void), int nargs, const sqInt *args)
{
	int i;

	memset(&current, 0, sizeof current);
	primFailCode = 0;
	stackArgs = nargs;
	for (i = 0; i < nargs; i++) {
		stack[i] = args[i];
	}
	inCall = 1;
	primitive();
	inCall = 0;
	current.code = primFailCode;
	if (!current.returned && !primFailCode) {
		protocolError("a primitive neither answered nor failed");
	}
	return current;
}
