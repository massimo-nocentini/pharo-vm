/* cbkGlue.c -- the callback kit's glue (cbkGlue.h): cbk_run, the request
 * objects made on the operation's stack (R-K3), the conversion of values
 * both ways, the destinations of op.buffers, and the two primitives of
 * CBK_PRIMITIVES.  Includes the VM's headers; compiled into each plugin
 * that uses the kit (cmake/plugins.cmake, pharo_add_callback_kit).
 *
 * Objects: every object is made with instantiateClassindexableSize, which
 * never collects (past eden's threshold Spur allocates in old space), so no
 * oop moves during one primitive invocation, on the VM's stack or on an
 * operation's.  The op object of the invocation that runs the kit is
 * opObject (0 outside one); no oop is kept in C past the invocation
 * (R-K1).  Integers outside the SmallInteger range are LargePositive- or
 * LargeNegativeIntegers of 8 bytes, floats a SmallFloat64 (floatObjectOf,
 * which allocates nothing for those) or a BoxedFloat64 of two words: never
 * an eden-only allocator, which aborts the VM when eden's reserve is spent.
 *
 * A destination or an answer that is a forwarder (a become: of it while
 * the image ran the callback) fails the resend with PrimErrBadArgument
 * before anything runs: the VM then follows the forwarders of the
 * primitive's arguments to its accessor depth (2 for every callback-capable
 * primitive: op, its slots, buffers' slots) and runs it again. */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sqConfig.h"
#include "virtualMachine.h"
#include "sqPlatformSpecific.h"

#include "cbkGlue.h"
#include "../core/cbkCore.h"

typedef char cbk_sqInt_must_have_64_bits[sizeof(sqInt) == 8 ? 1 : -1];

#define SMALLINTEGER_MAX ((((sqInt)1) << 60) - 1)
#define SMALLINTEGER_MIN (-(((sqInt)1) << 60))
#define MAX_KINDS 8

static struct VirtualMachine *vm;
static sqInt opObject;			/* the op object of the invocation in the kit, else 0 */
static cbk_op *finishedOp;


/*** Setup ***/

static int makeRequest(cbk_op *op);

int
cbk_init(struct VirtualMachine *anInterpreter)
{
	uint64_t seed;
	int local = 0;

	vm = anInterpreter;
	seed = (uint64_t)time(NULL) * 0x9E3779B97F4A7C15ull;
	seed ^= (uint64_t)clock() << 17;
	seed ^= (uint64_t)cbk_core_now_us() * 0xBF58476D1CE4E5B9ull;
	seed ^= (uint64_t)vm->getThisSessionID() * 0xD6E8FEB86659FD93ull;
	seed ^= (uint64_t)(uintptr_t)&vm;
	seed ^= (uint64_t)(uintptr_t)&local << 11;
	cbk_core_setup(seed, getenv("PHARO_CBK_BACKEND"));
	cbk_core_set_request_hook(makeRequest);
	opObject = 0;
	finishedOp = NULL;
	return 1;
}

int
cbk_shutdown(void)
{
	return cbk_core_shutdown();
}

int
cbk_backend(void)
{
	return cbk_core_backend();
}

size_t
cbk_stack_bytes_used(cbk_op *op)
{
	return cbk_core_stack_used(op);
}

size_t
cbk_stack_size(cbk_op *op)
{
	return cbk_core_kind(op)->stackSize;
}

int
cbk_handle_busy(uint64_t handle)
{
	return cbk_core_handle_busy(handle);
}


/*** Objects (kit stack: allowed calls only) ***/

/* CBK_KIT_STACK_BEGIN */

/* A new instance of cls with size slots or units, or 0 (every failure of
   the VM's instantiateClassindexableSize answers 0, setting the failure
   code or not) */
static sqInt
instantiate(sqInt cls, size_t size)
{
	return vm->instantiateClassindexableSize(cls, (sqInt)size);
}

static sqInt
bytesObject(sqInt cls, const void *p, size_t n)
{
	sqInt oop = instantiate(cls, n);

	if (oop && n) {
		memcpy(vm->firstIndexableField(oop), p, n);
	}
	return oop;
}

/* An Integer of int64: a SmallInteger, else a LargePositive- or
   LargeNegativeInteger of 8 bytes (the magnitude of any non-SmallInteger
   int64 needs all 8), or 0 */
static sqInt
integerObject(int64_t v)
{
	uint64_t magnitude;
	uint8_t *p;
	sqInt oop;
	int k;

	if (v >= SMALLINTEGER_MIN && v <= SMALLINTEGER_MAX) {
		return vm->integerObjectOf((sqInt)v);
	}
	magnitude = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
	oop = instantiate(v < 0 ? vm->classLargeNegativeInteger() : vm->classLargePositiveInteger(), 8);
	if (oop) {
		p = vm->firstIndexableField(oop);
		for (k = 0; k < 8; k++) {
			p[k] = (uint8_t)(magnitude >> (8 * k));
		}
	}
	return oop;
}

/* The VM's own test (cointerp.c isSmallFloatValue): the exponent field
   897..1151; or 0 with a zero mantissa (+-0.0); or 896 with a non-zero
   mantissa */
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

/* A Float: a SmallFloat64 when the VM has one for d (floatObjectOf
   allocates nothing then), else a BoxedFloat64 of two 32-bit words in
   native order (NaNs, infinities and -0.0 kept); or 0 */
static sqInt
floatObject(double d)
{
	sqInt oop;

	if (isSmallFloatValue(d)) {
		return vm->floatObjectOf(d);
	}
	oop = instantiate(vm->classFloat(), 2);
	if (oop) {
		memcpy(vm->firstIndexableField(oop), &d, sizeof d);
	}
	return oop;
}

/* The class of wide text of the current op: the class of its wideProto
   (an empty words object that is neither a Float nor a ByteString), 0 when
   it is nil, -1 when it is anything else */
static sqInt
wideClass(sqInt op)
{
	sqInt proto, cls;

	if (op == 0) {
		return 0;
	}
	proto = vm->fetchPointerofObject(CBK_OP_WIDE_PROTO, op);
	if (proto == vm->nilObject()) {
		return 0;
	}
	if (vm->isIntegerObject(proto) || !vm->isWords(proto) || vm->byteSizeOf(proto) != 0) {
		return -1;
	}
	cls = vm->fetchClassOf(proto);
	return cls == vm->classFloat() || cls == vm->classString() ? -1 : cls;
}

/* One code point of UTF-8 at p[0 .. n): its length (1..4), or 0 for an
   invalid sequence (overlong, a surrogate, above 0x10FFFF, truncated) */
static size_t
utf8Next(const uint8_t *p, size_t n, uint32_t *cp)
{
	uint32_t c = p[0];
	size_t len, k;
	uint32_t min;

	if (c < 0x80) {
		*cp = c;
		return 1;
	}
	if (c >= 0xC2 && c <= 0xDF) {
		len = 2; min = 0x80; c &= 0x1F;
	} else if (c >= 0xE0 && c <= 0xEF) {
		len = 3; min = 0x800; c &= 0x0F;
	} else if (c >= 0xF0 && c <= 0xF4) {
		len = 4; min = 0x10000; c &= 0x07;
	} else {
		return 0;
	}
	if (len > n) {
		return 0;
	}
	for (k = 1; k < len; k++) {
		if ((p[k] & 0xC0) != 0x80) {
			return 0;
		}
		c = (c << 6) | (p[k] & 0x3F);
	}
	if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
		return 0;
	}
	*cp = c;
	return len;
}

/* UTF-8 text: a ByteString when every code point is <= 0xFF, else an
   instance of the wide class (U+FFFD for each invalid byte), or a
   ByteArray of the bytes when there is no wide class; or 0 */
static sqInt
utf8Object(const uint8_t *p, size_t n, sqInt wide)
{
	size_t i = 0, chars = 0, len;
	uint32_t cp, most = 0;
	sqInt oop;

	while (i < n) {
		len = utf8Next(p + i, n - i, &cp);
		if (len == 0) {
			cp = 0xFFFD;
			len = 1;
		}
		most = cp > most ? cp : most;
		chars++;
		i += len;
	}
	if (most <= 0xFF) {
		uint8_t *q;

		if (chars == n) {
			return bytesObject(vm->classString(), p, n);
		}
		if (!(oop = instantiate(vm->classString(), chars))) {
			return 0;
		}
		q = vm->firstIndexableField(oop);
		for (i = 0; i < n; i += len) {
			len = utf8Next(p + i, n - i, &cp);
			*q++ = (uint8_t)cp;	/* (no invalid byte here: U+FFFD is > 0xFF) */
		}
		return oop;
	}
	if (wide <= 0) {
		return bytesObject(vm->classByteArray(), p, n);
	}
	if ((oop = instantiate(wide, chars))) {
		uint32_t *q = vm->firstIndexableField(oop);

		for (i = 0; i < n; i += len) {
			len = utf8Next(p + i, n - i, &cp);
			if (len == 0) {
				cp = 0xFFFD;
				len = 1;
			}
			*q++ = cp;
		}
	}
	return oop;
}

/* UCS-4 units: a ByteString when every unit is <= 0xFF, else an instance
   of the wide class (units kept as they are), or a ByteArray of the units'
   bytes without one; or 0 */
static sqInt
ucs4Object(const uint32_t *p, size_t n, sqInt wide)
{
	size_t i;
	uint32_t most = 0;
	sqInt oop;

	for (i = 0; i < n; i++) {
		most = p[i] > most ? p[i] : most;
	}
	if (most <= 0xFF) {
		if ((oop = instantiate(vm->classString(), n))) {
			uint8_t *q = vm->firstIndexableField(oop);

			for (i = 0; i < n; i++) {
				q[i] = (uint8_t)p[i];
			}
		}
		return oop;
	}
	if (wide <= 0) {
		return bytesObject(vm->classByteArray(), p, n * 4);
	}
	if ((oop = instantiate(wide, n)) && n) {
		memcpy(vm->firstIndexableField(oop), p, n * 4);
	}
	return oop;
}

sqInt
cbk_object_of(const cbk_value *v)
{
	sqInt oop;
	size_t i;

	switch (v->kind) {
	case CBK_NIL:
		return vm->nilObject();
	case CBK_BOOL:
		return v->u.i ? vm->trueObject() : vm->falseObject();
	case CBK_INT:
		return integerObject(v->u.i);
	case CBK_FLOAT:
		return floatObject(v->u.d);
	case CBK_UTF8:
		return utf8Object(v->u.s.p, v->u.s.n, wideClass(opObject));
	case CBK_LATIN1:
		return bytesObject(vm->classString(), v->u.s.p, v->u.s.n);
	case CBK_UCS4:
		return ucs4Object(v->u.s.p, v->u.s.n, wideClass(opObject));
	case CBK_BYTES:
		return bytesObject(vm->classByteArray(), v->u.s.p, v->u.s.n);
	case CBK_INTS:
		if ((oop = instantiate(vm->classArray(), v->u.s.n))) {
			const int64_t *q = v->u.s.p;

			for (i = 0; i < v->u.s.n; i++) {
				sqInt e = integerObject(q[i]);

				if (!e) {
					return 0;
				}
				vm->storePointerofObjectwithValue((sqInt)i, oop, e);
			}
		}
		return oop;
	default:
		return vm->nilObject();
	}
}

sqInt
cbk_destination(cbk_op *op, int i)
{
	sqInt buffers;

	(void)op;
	if (opObject == 0) {
		return vm->nilObject();
	}
	buffers = vm->fetchPointerofObject(CBK_OP_BUFFERS, opObject);
	if (!vm->isPointers(buffers) || i < 0 || i >= vm->slotSizeOf(buffers)) {
		return vm->nilObject();
	}
	return vm->fetchPointerofObject(i, buffers);
}

/* The request hook of cbk_call (cbk_core_set_request_hook): on op's stack,
   just before the switch back, the request objects into the op object:
   requestArgs (an Array of the values), requestTag, requestSeq.  Answers
   0, or -PrimErrNoMemory when object memory has no room for them now
   (instantiateClassindexableSize never collects nor grows: the image
   does, and the glue makes them again at its next send, on the VM's
   stack) */
static int
makeRequest(cbk_op *op)
{
	const cbk_value *args;
	int nargs, i;
	uint32_t accept;
	int32_t tag = cbk_core_request(op, &args, &nargs, &accept);
	sqInt array, e;

	if (opObject == 0) {
		return PrimErrInappropriate;
	}
	if (!(array = instantiate(vm->classArray(), (size_t)nargs))) {
		return -PrimErrNoMemory;
	}
	for (i = 0; i < nargs; i++) {
		if (!(e = cbk_object_of(&args[i]))) {
			return -PrimErrNoMemory;
		}
		vm->storePointerofObjectwithValue(i, array, e);
	}
	vm->storePointerofObjectwithValue(CBK_OP_REQUEST_TAG, opObject, vm->integerObjectOf(tag));
	vm->storePointerofObjectwithValue(CBK_OP_REQUEST_ARGS, opObject, array);
	vm->storePointerofObjectwithValue(CBK_OP_REQUEST_SEQ, opObject,
		vm->integerObjectOf((sqInt)(cbk_core_seq(op) & (uint64_t)SMALLINTEGER_MAX)));
	return 0;
}

/* The bytes the objects of op's pending request take at most (headers
   included), for the image's growth of object memory */
static int64_t
requestBytes(cbk_op *op)
{
	const cbk_value *args;
	int nargs, i;
	int64_t bytes;

	cbk_core_request(op, &args, &nargs, NULL);
	bytes = 16 + 8 * (int64_t)nargs;
	for (i = 0; i < nargs; i++) {
		switch (args[i].kind) {
		case CBK_INT: case CBK_FLOAT: bytes += 24; break;
		case CBK_UTF8: case CBK_UCS4: bytes += 24 + 4 * (int64_t)args[i].u.s.n; break;
		case CBK_LATIN1: case CBK_BYTES: bytes += 24 + (int64_t)args[i].u.s.n; break;
		case CBK_INTS: bytes += 24 + 32 * (int64_t)args[i].u.s.n; break;
		default: break;
		}
	}
	return bytes;
}

void
cbk_abort(cbk_op *op, sqInt failCode)
{
	cbk_core_abort(op, (int)failCode);
}

void
cbk_abort_no_room(cbk_op *op, size_t bytes)
{
	cbk_core_need_bytes(op, bytes);
	cbk_core_abort(op, PrimErrNoMemory);
}

/* CBK_KIT_STACK_END */


/*** Answers (VM stack) ***/

/* An Integer (a SmallInteger, or a LargePositive/NegativeInteger of any
   size) into *value: 1, 0 when oop is no Integer, -1 when it is outside
   int64 */
static int
int64Of(sqInt oop, int64_t *value)
{
	sqInt cls;
	const uint8_t *p;
	uint64_t magnitude = 0;
	size_t n, k;

	if (vm->isIntegerObject(oop)) {
		*value = (int64_t)vm->integerValueOf(oop);
		return 1;
	}
	if (!vm->isBytes(oop)) {
		return 0;
	}
	cls = vm->fetchClassOf(oop);
	if (cls != vm->classLargePositiveInteger() && cls != vm->classLargeNegativeInteger()) {
		return 0;
	}
	n = (size_t)vm->byteSizeOf(oop);
	p = vm->firstIndexableField(oop);
	if (n != 0 && p == NULL) {
		return 0;
	}
	for (k = 0; k < n; k++) {
		if (k >= 8) {
			if (p[k] != 0) {
				return -1;
			}
		} else {
			magnitude |= (uint64_t)p[k] << (8 * k);
		}
	}
	if (cls == vm->classLargePositiveInteger()) {
		if (magnitude > (uint64_t)INT64_MAX) {
			return -1;
		}
		*value = (int64_t)magnitude;
	} else {
		if (magnitude > (uint64_t)INT64_MAX + 1) {
			return -1;
		}
		*value = magnitude == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)magnitude;
	}
	return 1;
}

/* Latin-1 bytes as UTF-8 into op's answer buffer (or a static one) */
static int
latin1ToUtf8(cbk_op *op, const uint8_t *p, size_t n, cbk_value *v)
{
	size_t i, extra = 0;
	uint8_t *q;

	for (i = 0; i < n; i++) {
		extra += p[i] >= 0x80;
	}
	if (extra == 0) {
		v->kind = CBK_UTF8;
		v->u.s.p = p;
		v->u.s.n = n;
		return 1;
	}
	if (op == NULL || (q = cbk_core_answer_buffer(op, n + extra)) == NULL) {
		return -1;
	}
	v->kind = CBK_UTF8;
	v->u.s.p = q;
	v->u.s.n = n + extra;
	for (i = 0; i < n; i++) {
		if (p[i] < 0x80) {
			*q++ = p[i];
		} else {
			*q++ = (uint8_t)(0xC0 | (p[i] >> 6));
			*q++ = (uint8_t)(0x80 | (p[i] & 0x3F));
		}
	}
	return 1;
}

/* Code points as UTF-8 into op's answer buffer: surrogates and values
   above 0x10FFFF become U+FFFD */
static int
ucs4ToUtf8(cbk_op *op, const uint32_t *p, size_t n, cbk_value *v)
{
	uint8_t *q;
	size_t i;

	if (op == NULL || (q = cbk_core_answer_buffer(op, n * 4)) == NULL) {
		return -1;
	}
	v->kind = CBK_UTF8;
	v->u.s.p = q;
	for (i = 0; i < n; i++) {
		uint32_t c = p[i];

		if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
			c = 0xFFFD;
		}
		if (c < 0x80) {
			*q++ = (uint8_t)c;
		} else if (c < 0x800) {
			*q++ = (uint8_t)(0xC0 | (c >> 6));
			*q++ = (uint8_t)(0x80 | (c & 0x3F));
		} else if (c < 0x10000) {
			*q++ = (uint8_t)(0xE0 | (c >> 12));
			*q++ = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
			*q++ = (uint8_t)(0x80 | (c & 0x3F));
		} else {
			*q++ = (uint8_t)(0xF0 | (c >> 18));
			*q++ = (uint8_t)(0x80 | ((c >> 12) & 0x3F));
			*q++ = (uint8_t)(0x80 | ((c >> 6) & 0x3F));
			*q++ = (uint8_t)(0x80 | (c & 0x3F));
		}
	}
	v->u.s.n = (size_t)(q - (uint8_t *)v->u.s.p);
	return 1;
}

/* Bytes as UCS-4 units into op's answer buffer */
static int
latin1ToUcs4(cbk_op *op, const uint8_t *p, size_t n, cbk_value *v)
{
	uint32_t *q;
	size_t i;

	if (op == NULL || (q = cbk_core_answer_buffer(op, n * 4 + 4)) == NULL) {
		return -1;
	}
	for (i = 0; i < n; i++) {
		q[i] = p[i];
	}
	v->kind = CBK_UCS4;
	v->u.s.p = q;
	v->u.s.n = n;
	return 1;
}

/* 1, 0 (no accepted kind), -1 (no C memory) */
static int
valueOf(cbk_op *op, sqInt oop, uint32_t accept, cbk_value *v)
{
	int64_t i;
	sqInt cls, wide;
	int r;

	memset(v, 0, sizeof *v);
	if (vm->isIntegerObject(oop)) {
		i = (int64_t)vm->integerValueOf(oop);
		goto integer;
	}
	if (oop == vm->nilObject()) {
		v->kind = CBK_NIL;
		return (accept & CBK_ACCEPT(CBK_NIL)) != 0;
	}
	if (oop == vm->trueObject() || oop == vm->falseObject()) {
		v->kind = CBK_BOOL;
		v->u.i = oop == vm->trueObject();
		return (accept & CBK_ACCEPT(CBK_BOOL)) != 0;
	}
	if (vm->isFloatObject(oop)) {
		v->kind = CBK_FLOAT;
		v->u.d = vm->floatValueOf(oop);
		return (accept & CBK_ACCEPT(CBK_FLOAT)) != 0;
	}
	/* (a Character, another immediate, or a forwarder: none of the three
	   formats, which answer false for immediates) */
	if (!(vm->isPointers(oop) || vm->isBytes(oop) || vm->isWords(oop))) {
		return 0;
	}
	cls = vm->fetchClassOf(oop);
	if (cls == vm->classLargePositiveInteger() || cls == vm->classLargeNegativeInteger()) {
		if (int64Of(oop, &i) != 1) {
			return 0;	/* outside int64 */
		}
		goto integer;
	}
	if (cls == vm->classString() || (vm->isBytes(oop) && vm->isMemberOf(oop, (char *)"ByteSymbol"))) {
		const uint8_t *p = vm->firstIndexableField(oop);
		size_t n = (size_t)vm->byteSizeOf(oop);

		if (accept & CBK_ACCEPT(CBK_LATIN1)) {
			v->kind = CBK_LATIN1;
			v->u.s.p = p;
			v->u.s.n = n;
			return 1;
		}
		if (accept & CBK_ACCEPT(CBK_UTF8)) {
			return latin1ToUtf8(op, p, n, v);
		}
		if (accept & CBK_ACCEPT(CBK_UCS4)) {
			return latin1ToUcs4(op, p, n, v);
		}
		return 0;
	}
	wide = wideClass(opObject);
	if (vm->isWords(oop) && ((wide > 0 && cls == wide) || vm->isMemberOf(oop, (char *)"WideSymbol"))) {
		const uint32_t *p = vm->firstIndexableField(oop);
		size_t n = (size_t)vm->byteSizeOf(oop) / 4;

		if (accept & CBK_ACCEPT(CBK_UCS4)) {
			v->kind = CBK_UCS4;
			v->u.s.p = p;
			v->u.s.n = n;
			return 1;
		}
		if (accept & CBK_ACCEPT(CBK_UTF8)) {
			return ucs4ToUtf8(op, p, n, v);
		}
		return 0;
	}
	if (cls == vm->classByteArray()) {
		v->kind = CBK_BYTES;
		v->u.s.p = vm->firstIndexableField(oop);
		v->u.s.n = (size_t)vm->byteSizeOf(oop);
		return (accept & CBK_ACCEPT(CBK_BYTES)) != 0;
	}
	if (cls == vm->classArray() && (accept & CBK_ACCEPT(CBK_INTS))) {
		size_t n = (size_t)vm->slotSizeOf(oop), k;
		int64_t *q;

		if (op == NULL || (q = cbk_core_answer_buffer(op, n * 8 + 8)) == NULL) {
			return -1;
		}
		for (k = 0; k < n; k++) {
			if (int64Of(vm->fetchPointerofObject((sqInt)k, oop), &q[k]) != 1) {
				return 0;
			}
		}
		v->kind = CBK_INTS;
		v->u.s.p = q;
		v->u.s.n = n;
		return 1;
	}
	return 0;

integer:
	v->u.i = i;
	if (accept & CBK_ACCEPT(CBK_INT)) {
		v->kind = CBK_INT;
		return 1;
	}
	if (accept & CBK_ACCEPT(CBK_FLOAT)) {
		v->kind = CBK_FLOAT;
		v->u.d = (double)i;
		return 1;
	}
	v->kind = CBK_INT;
	r = 0;
	return r;
}

int
cbk_value_of(cbk_op *op, sqInt oop, uint32_t accept, cbk_value *v)
{
	return valueOf(op, oop, accept, v) == 1;
}


/*** Operations ***/

static sqInt
failRun(sqInt code)
{
	if (code != 0) {
		vm->primitiveFailFor(code);
	}
	return CBK_RUN_FAILED;
}

/* A CallbackKitOperation: a pointers object with the slots of the layout
   (DC-8, checked at every use) */
static int
isOp(sqInt oop)
{
	return vm->isPointers(oop) && vm->slotSizeOf(oop) >= CBK_OP_SLOTS;
}

/* The bits of a 32-bit mask */
static int
bitCount(uint32_t m)
{
	int n = 0;

	for (; m; m &= m - 1) {
		n++;
	}
	return n;
}

/* op.buffers: an Array of the destinations of the arguments of
   k->destinations (in argument order); 0 when it could not be made */
static int
makeBuffers(const cbk_kind_config *k, sqInt op)
{
	sqInt argc = vm->methodArgumentCount(), buffers;
	int n = bitCount(k->destinations), j = 0, i;

	if (!(buffers = instantiate(vm->classArray(), (size_t)n))) {
		return 0;
	}
	for (i = 0; i < 32 && i < argc; i++) {
		if (k->destinations & (1u << i)) {
			vm->storePointerofObjectwithValue(j++, buffers, vm->stackValue(argc - 1 - i));
		}
	}
	vm->storePointerofObjectwithValue(CBK_OP_BUFFERS, op, buffers);
	return 1;
}

/* Whether op.buffers holds the kind's count of objects that are no
   forwarders: objects of a pointers, bytes or words format (the usual
   destinations: one or two proxy calls each), SmallIntegers or SmallFloat64s
   (a Character destination is refused too); then whether the kind's own
   check (destinationsValid) accepts them for the operation c: the image ran
   since the last send and may have stored into op.buffers or changed its
   objects (a read-only Array, a ByteArray in place of the wide prototype),
   which the sinks on the kit's stack, where isOopImmutable is not allowed
   (R-K2), would write into.  VM stack only. */
static int
destinationsOk(const cbk_kind_config *k, sqInt op, cbk_op *c)
{
	sqInt buffers, d;
	int n, i;

	if (k->destinations == 0) {
		return 1;
	}
	n = bitCount(k->destinations);
	buffers = vm->fetchPointerofObject(CBK_OP_BUFFERS, op);
	if (!vm->isPointers(buffers) || vm->slotSizeOf(buffers) != n) {
		return 0;
	}
	for (i = 0; i < n; i++) {
		d = vm->fetchPointerofObject(i, buffers);
		if (!(vm->isPointers(d) || vm->isWordsOrBytes(d) || vm->isIntegerObject(d) || vm->isFloatObject(d))) {
			return 0;
		}
	}
	return k->destinationsValid == NULL
	       || k->destinationsValid(cbk_state(c), (int64_t)buffers, (int64_t)vm->fetchPointerofObject(CBK_OP_WIDE_PROTO, op));
}

/* The op object back to a fresh one, but for its id (a closed op keeps its
   dead id: SPEC 4.3) */
static void
dropReferences(sqInt op)
{
	vm->storePointerofObjectwithValue(CBK_OP_BUFFERS, op, vm->nilObject());
	vm->storePointerofObjectwithValue(CBK_OP_REQUEST_ARGS, op, vm->nilObject());
}

/* A request that could not be made: the op stays pending with its
   requestArgs the bytes the request needs (a SmallInteger, requestSeq
   unchanged), and the primitive answers the op as for any request; the
   image sees requestArgs is no Array, collects (and grows memory by that
   much if the collection did not free it) and sends the primitive again.
   Not a PrimErrNoMemory failure: the VM would retry the primitive after a
   scavenge and a full GC of its own, which cannot grow memory, and its
   CoInterpreter>>ceActivateFailingPrimitiveMethod: then reads the method
   header through its argument, which that full GC does not update (the
   assert VM reports it) */
static sqInt
undelivered(cbk_op *c, sqInt op)
{
	int64_t bytes = requestBytes(c);

	if (vm->failed()) {
		vm->primitiveFailFor(0);	/* (an allocation that set the failure code) */
	}
	vm->storePointerofObjectwithValue(CBK_OP_REQUEST_ARGS, op,
		vm->integerObjectOf((sqInt)(bytes > SMALLINTEGER_MAX ? SMALLINTEGER_MAX : bytes)));
	return CBK_RUN_PENDING;
}

/* No room in object memory for what a fresh operation, or one that just
   finished, had to make (op.buffers; a sink's objects): the op object is
   made fresh again (id 0, sequence numbers 0) with requestArgs the bytes
   needed, and the primitive answers it as for a request; the image's run:
   collects and grows memory (makeRoom) and sends the primitive again,
   which starts the operation afresh.  Not a PrimErrNoMemory failure: the
   VM would retry the primitive after a full GC of its own and then read
   the method's header through a pointer that GC does not update
   (CoInterpreter>>ceActivateFailingPrimitiveMethod:; see undelivered) */
static sqInt
noRoom(sqInt op, size_t bytes)
{
	sqInt zero = vm->integerObjectOf(0);

	if (vm->failed()) {
		vm->primitiveFailFor(0);
	}
	if (bytes < CBK_NO_ROOM_BYTES) {
		bytes = CBK_NO_ROOM_BYTES;
	}
	vm->storePointerofObjectwithValue(CBK_OP_ID, op, zero);
	vm->storePointerofObjectwithValue(CBK_OP_REQUEST_SEQ, op, zero);
	vm->storePointerofObjectwithValue(CBK_OP_ANSWER_SEQ, op, zero);
	vm->storePointerofObjectwithValue(CBK_OP_BUFFERS, op, vm->nilObject());
	vm->storePointerofObjectwithValue(CBK_OP_ANSWER, op, vm->nilObject());
	vm->storePointerofObjectwithValue(CBK_OP_REQUEST_ARGS, op,
		vm->integerObjectOf((sqInt)(bytes > (size_t)SMALLINTEGER_MAX ? (size_t)SMALLINTEGER_MAX : bytes)));
	return CBK_RUN_PENDING;
}

sqInt
cbk_return_no_room(sqInt opIndex, size_t bytes)
{
	sqInt op = vm->stackValue(opIndex);

	if (!isOp(op)) {
		return vm->primitiveFailFor(PrimErrBadArgument);
	}
	noRoom(op, bytes);
	return vm->methodReturnValue(op);
}

/* The answer of a live op's pending request (VM stack, before the
   resume): every check of a resume (agy u6 A2, A10, A1; the w4 review's
   A3), then the answer converted for the library.  Answers 0 to resume,
   CBK_RUN_FAILED (the failure set) or CBK_RUN_PENDING (a request that the
   operation's stack could not make, made here) */
static sqInt
answerLive(const cbk_kind_config *k, sqInt op, cbk_op *c, uint64_t handle, sqInt answerOop)
{
	cbk_value answer;
	uint32_t accept;
	uint64_t seq;
	sqInt seqOop;
	int rc, notMade;

	if (!cbk_core_pending_request(c, k, handle, &seq, &accept, &notMade)) {
		return failRun(PrimErrInappropriate);
	}
	if (cbk_core_lifo_blocked(c)) {
		/* an op of its LIFO group opened after it (inside one of its
		   blocks) is live: resuming it now would run the outer library
		   call under the inner one (SQLite: the outer statement to its
		   end beneath a running inner one, whose statement journal then
		   loses the outer writes, agy u6 A2), as a close would */
		return failRun(PrimErrInappropriate);
	}
	if (wideClass(op) < 0) {
		/* the op's wideProto replaced (or forwarded) while a block ran:
		   the wide text of this request's answer, and of the next
		   requests, would arrive as ByteArrays (agy u6 A10); checked
		   before the request is made here too (agy's w4 review, A3) */
		return failRun(PrimErrBadArgument);
	}
	if (notMade) {
		/* the request's objects, which the operation's stack could not
		   make: here, now that the image collected or grew memory */
		opObject = op;
		rc = makeRequest(c);
		opObject = 0;
		return rc == 0 ? (cbk_core_delivered(c), CBK_RUN_PENDING) : undelivered(c, op);
	}
	seqOop = vm->fetchPointerofObject(CBK_OP_ANSWER_SEQ, op);
	if (!vm->isIntegerObject(seqOop)
	    || (uint64_t)vm->integerValueOf(seqOop) != (seq & (uint64_t)SMALLINTEGER_MAX)) {
		return failRun(PrimErrInappropriate);
	}
	if (!destinationsOk(k, op, c)) {
		/* forwarders: the VM follows them and retries; anything else
		   the kind refuses reaches the image as PrimErrBadArgument, the
		   op still pending (its close aborts it) */
		return failRun(PrimErrBadArgument);
	}
	opObject = op;		/* (the wide class of the answer) */
	rc = valueOf(c, answerOop, accept, &answer);
	opObject = 0;
	if (rc != 1) {
		return failRun(rc < 0 ? PrimErrNoCMemory : PrimErrCallbackError);
	}
	if (cbk_core_answer(c, CBK_OK, &answer) != 0) {
		return failRun(PrimErrNoCMemory);
	}
	return 0;
}

/* Runs c's body on its stack until its next request or its end (op the
   op object): CBK_RUN_PENDING, CBK_RUN_DONE (*result the body's answer,
   op the current op object until cbk_release) or CBK_RUN_FAILED */
static sqInt
resumeBody(cbk_op *c, sqInt op, int *result)
{
	int rc, failCode;

	opObject = op;
	rc = cbk_core_resume(c);
	if (rc == CBK_CORE_PENDING) {
		opObject = 0;
		return cbk_core_undelivered(c) ? undelivered(c, op) : CBK_RUN_PENDING;
	}
	/* done (the op object stays the current one until cbk_release) */
	failCode = cbk_core_fail_code(c);
	if (failCode == 0 && vm->failed()) {
		failCode = (int)vm->primitiveFailureCode();
		failCode = failCode ? failCode : PrimErrNoMemory;
	}
	if (failCode == PrimErrNoMemory) {
		/* a sink's object could not be made (cbk_abort_no_room) */
		size_t bytes = cbk_core_needed_bytes(c);

		cbk_core_free(c);
		opObject = 0;
		return noRoom(op, bytes);
	}
	if (failCode != 0) {
		vm->storePointerofObjectwithValue(CBK_OP_ID, op, vm->integerObjectOf(0));
		dropReferences(op);
		cbk_core_free(c);
		opObject = 0;
		return failRun(failCode);
	}
	finishedOp = c;
	*result = cbk_core_result(c);
	return CBK_RUN_DONE;
}

sqInt
cbk_run(const cbk_kind_config *k, sqInt opIndex, uint64_t handle, cbk_body body, const void *state, int *result)
{
	sqInt op, idOop, zero, rc;
	cbk_op *c;
	int64_t id;
	int status;

	op = vm->stackValue(opIndex);
	if (!isOp(op)) {
		return failRun(cbk_core_backend() != CBK_BACKEND_COROUTINE ? PrimErrUnsupported : PrimErrBadArgument);
	}
	idOop = vm->fetchPointerofObject(CBK_OP_ID, op);
	if (!vm->isIntegerObject(idOop)) {
		return failRun(PrimErrBadArgument);
	}
	id = (int64_t)vm->integerValueOf(idOop);
	if (id == 0) {
		/* a fresh op */
		if (cbk_core_backend() != CBK_BACKEND_COROUTINE) {
			return failRun(PrimErrUnsupported);
		}
		if (wideClass(op) < 0) {
			return failRun(PrimErrBadArgument);
		}
		c = cbk_core_open(k, handle, body, state, &status);
		if (c == NULL) {
			return failRun(status == CBK_TOO_DEEP ? PrimErrLimitExceeded
				: status == CBK_UNAVAILABLE ? PrimErrUnsupported : PrimErrNoCMemory);
		}
		if (!makeBuffers(k, op)) {
			/* (an Array of the destinations: its header and slots) */
			cbk_core_free(c);
			return noRoom(op, (size_t)(16 + 8 * bitCount(k->destinations)));
		}
		zero = vm->integerObjectOf(0);
		vm->storePointerofObjectwithValue(CBK_OP_ID, op, vm->integerObjectOf((sqInt)cbk_core_id(c)));
		vm->storePointerofObjectwithValue(CBK_OP_REQUEST_SEQ, op, zero);
		vm->storePointerofObjectwithValue(CBK_OP_ANSWER_SEQ, op, zero);
		vm->storePointerofObjectwithValue(CBK_OP_REQUEST_ARGS, op, vm->nilObject());
		vm->storePointerofObjectwithValue(CBK_OP_ANSWER, op, vm->nilObject());
	} else {
		/* a live op: the answer of its pending request */
		c = cbk_core_lookup(id);
		if (c == NULL) {
			return failRun(cbk_core_backend() != CBK_BACKEND_COROUTINE ? PrimErrUnsupported : PrimErrNotFound);
		}
		if ((rc = answerLive(k, op, c, handle, vm->fetchPointerofObject(CBK_OP_ANSWER, op))) != 0) {
			return rc;
		}
	}
	return resumeBody(c, op, result);
}

int64_t
cbk_op_id(sqInt op)
{
	sqInt idOop;

	if (!isOp(op)) {
		return 0;
	}
	idOop = vm->fetchPointerofObject(CBK_OP_ID, op);
	return vm->isIntegerObject(idOop) ? (int64_t)vm->integerValueOf(idOop) : 0;
}

sqInt
cbk_return_pending(sqInt opIndex)
{
	return vm->methodReturnValue(vm->stackValue(opIndex));
}

cbk_op *
cbk_finished(void)
{
	return finishedOp;
}

void
cbk_release(void)
{
	if (finishedOp == NULL) {
		return;
	}
	if (opObject != 0) {
		vm->storePointerofObjectwithValue(CBK_OP_ID, opObject, vm->integerObjectOf(0));
		dropReferences(opObject);
	}
	cbk_core_free(finishedOp);
	finishedOp = NULL;
	opObject = 0;
}

void
cbk_release_refused(void)
{
	if (finishedOp == NULL) {
		return;
	}
	if (opObject != 0) {
		dropReferences(opObject);
	}
	cbk_core_free(finishedOp);
	finishedOp = NULL;
	opObject = 0;
}


/*** The kit's primitives ***/

sqInt
cbk_primitive_close(void)
{
	sqInt op, idOop;
	cbk_op *c;
	int result;

	if (vm->methodArgumentCount() != 1) {
		return vm->primitiveFailFor(PrimErrBadNumArgs);
	}
	op = vm->stackValue(0);
	if (!isOp(op)) {
		return vm->primitiveFailFor(PrimErrBadArgument);
	}
	idOop = vm->fetchPointerofObject(CBK_OP_ID, op);
	if (!vm->isIntegerObject(idOop)) {
		return vm->primitiveFailFor(PrimErrBadArgument);
	}
	c = cbk_core_lookup((int64_t)vm->integerValueOf(idOop));
	if (c == NULL || !cbk_core_pending(c)) {
		/* not live (idempotent), or running: never from its own body */
		return vm->methodReturnValue(vm->nilObject());
	}
	if (cbk_core_lifo_blocked(c)) {
		/* an operation of its LIFO group nested in it is live: that one
		   first (cbk_set_lifo_group) */
		return vm->primitiveFailFor(PrimErrInappropriate);
	}
	/* the body unwinds on op's stack and its sinks read op.buffers: unless
	   they pass the resume's check, it sees no destination at all (nil) */
	opObject = wideClass(op) >= 0 && destinationsOk(cbk_core_kind(c), op, c) ? op : 0;
	result = cbk_core_close(c);
	opObject = 0;
	dropReferences(op);
	if (vm->failed()) {
		/* an allocation of the unwinding body failed (none does today: a
		   closing op's calls answer CBK_ABORT before any object is made):
		   the op is closed anyway, so the close answers as usual (agy u6 A8) */
		vm->primitiveFailFor(0);
	}
	return vm->methodReturnValue(vm->integerObjectOf((sqInt)result));
}

sqInt
cbk_primitive_resume(const cbk_kind_config *const *kinds, int count)
{
	const cbk_kind_config *k;
	sqInt op, idOop, rc;
	cbk_op *c;
	int i, result;

	if (vm->methodArgumentCount() != 2) {
		return vm->primitiveFailFor(PrimErrBadNumArgs);
	}
	op = vm->stackValue(1);
	if (!isOp(op)) {
		return vm->primitiveFailFor(cbk_core_backend() != CBK_BACKEND_COROUTINE ? PrimErrUnsupported : PrimErrBadArgument);
	}
	idOop = vm->fetchPointerofObject(CBK_OP_ID, op);
	if (!vm->isIntegerObject(idOop)) {
		return vm->primitiveFailFor(PrimErrBadArgument);
	}
	if (vm->integerValueOf(idOop) == 0) {
		/* a fresh op: its own primitive starts it */
		return vm->primitiveFailFor(cbk_core_backend() != CBK_BACKEND_COROUTINE ? PrimErrUnsupported : PrimErrInappropriate);
	}
	c = cbk_core_lookup((int64_t)vm->integerValueOf(idOop));
	if (c == NULL) {
		return vm->primitiveFailFor(cbk_core_backend() != CBK_BACKEND_COROUTINE ? PrimErrUnsupported : PrimErrNotFound);
	}
	/* an operation of one of this plugin's kinds (a builtin plugin of the
	   same kit copy has others: Emscripten), which knows its end */
	k = cbk_core_kind(c);
	for (i = 0; i < count && kinds[i] != k; i++) {
	}
	if (i == count || k->finish == NULL) {
		return vm->primitiveFailFor(PrimErrInappropriate);
	}
	/* (op's own kind and handle: the check of a resend's primitive and
	   library handle has nothing to compare here) */
	if ((rc = answerLive(k, op, c, cbk_handle(c), vm->stackValue(0))) == 0) {
		rc = resumeBody(c, op, &result);
	}
	if (rc == CBK_RUN_FAILED) {
		return 0;
	}
	if (rc == CBK_RUN_PENDING) {
		return vm->methodReturnValue(op);
	}
	return (sqInt)k->finish(1, result);
}

static sqInt
stringObject(const char *s)
{
	return bytesObject(vm->classString(), s, strlen(s));
}

sqInt
cbk_primitive_info(const cbk_kind_config *const *kinds, int count)
{
	sqInt info, kindsArray, pair, s;
	uint64_t calls, aborts;
	int k, kindCount = kinds == NULL || count < 0 ? 0 : count > MAX_KINDS ? MAX_KINDS : count;

	if (vm->methodArgumentCount() != 0) {
		return vm->primitiveFailFor(PrimErrBadNumArgs);
	}
	cbk_core_stats(&calls, &aborts);
	/* (nothing collects during the primitive: the oops stay valid) */
	if (!(info = instantiate(vm->classArray(), 8)) || !(kindsArray = instantiate(vm->classArray(), (size_t)kindCount))) {
		return vm->failed() ? 0 : vm->primitiveFailFor(PrimErrNoMemory);
	}
	for (k = 0; k < kindCount; k++) {
		if (!(pair = instantiate(vm->classArray(), 2)) || !(s = stringObject(kinds[k]->name))) {
			return vm->failed() ? 0 : vm->primitiveFailFor(PrimErrNoMemory);
		}
		vm->storePointerofObjectwithValue(0, pair, s);
		vm->storePointerofObjectwithValue(1, pair, vm->integerObjectOf((sqInt)kinds[k]->stackSize));
		vm->storePointerofObjectwithValue(k, kindsArray, pair);
	}
	if (!(s = stringObject(cbk_core_backend_name()))) {
		return vm->failed() ? 0 : vm->primitiveFailFor(PrimErrNoMemory);
	}
	vm->storePointerofObjectwithValue(0, info, s);
	vm->storePointerofObjectwithValue(1, info, vm->integerObjectOf(cbk_core_live()));
	vm->storePointerofObjectwithValue(2, info, vm->integerObjectOf(CBK_MAX_OPS));
	vm->storePointerofObjectwithValue(3, info, integerObject((int64_t)(calls & INT64_MAX)));
	vm->storePointerofObjectwithValue(4, info, integerObject((int64_t)(aborts & INT64_MAX)));
	vm->storePointerofObjectwithValue(5, info, kindsArray);
	vm->storePointerofObjectwithValue(6, info, vm->integerObjectOf(CBK_OP_LAYOUT_VERSION));
	if (!(s = stringObject(cbk_core_switch_name()))) {
		return vm->failed() ? 0 : vm->primitiveFailFor(PrimErrNoMemory);
	}
	vm->storePointerofObjectwithValue(7, info, s);
	return vm->methodReturnValue(info);
}
