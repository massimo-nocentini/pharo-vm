/* MD5Plugin: the MD5 block transform of RFC 1321 for the class MD5 of the
 * image (System-Hashing), with the primitives of the MD5Plugin of Squeak's
 * CryptographyPlugins (MD5>>#primProcessBuffer:withState:, MD5
 * class>>#isPluginAvailable, and the two that Squeak's MD5 uses as well).
 *
 * Written for this tree, not translated from Slang: the C that Slang made of
 * CryptographyPlugins-eem.14 was taken out in 2019 (7c96a0c4b, "The MD5
 * plugin only works in 32-bits"); it did not check the sizes of its
 * arguments (a ByteArray shorter than 64 bytes was read past its end, and a
 * state shorter than 16 bytes written past its end), wrote into read-only
 * objects, and read the words of the block in the byte order of the
 * machine.  Here the block and the state are ByteArrays of exactly 64 and 16
 * bytes, little-endian words, the state must not be read-only, and every
 * operation is on uint32_t, whatever the width of sqInt.
 *
 * The stock MD5 of Pharo 15 keeps its state in a literal ByteArray
 * (MD5>>#initialize), which is read-only and shared by every instance:
 * this plugin refuses to change it (PrimErrNoModification), so that image
 * needs MD5>>#initialize to copy its literal before the plugin can be used
 * (cmake/plugins.cmake, FEATURE_PLUGIN_MD5, and docs/WebAssembly.md).
 */

#include "config.h"
#include <stdint.h>
#include <string.h>

/* Default EXPORT macro that does nothing (see comment in sq.h): */
#define EXPORT(returnType) returnType

/* Do not include the entire sq.h file but just those parts needed. */
#include "sqConfig.h"			/* Configuration options */
#include "virtualMachine.h"	/*  The virtual machine proxy definition */
#include "sqPlatformSpecific.h"	/* Platform specific definitions */

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

#define PrimErrBadArgument 3
#define PrimErrBadNumArgs 5
#define PrimErrNoModification 8

EXPORT(const char*) getModuleName(void);
EXPORT(sqInt) setInterpreter(struct VirtualMachine *anInterpreter);
EXPORT(void) primitivePluginAvailable(void);
EXPORT(void) primitiveInitializeState(void);
EXPORT(void) primitiveProcessBufferWithState(void);
EXPORT(void) primitiveDecodeState(void);

#if !defined(SQUEAK_BUILTIN_PLUGIN)
static sqInt (*byteSizeOf)(sqInt oop);
static void * (*firstIndexableField)(sqInt oop);
static sqInt (*isBytes)(sqInt oop);
static sqInt (*isOopImmutable)(sqInt oop);
static sqInt (*methodArgumentCount)(void);
static sqInt (*methodReturnBool)(sqInt boolean);
static sqInt (*pop)(sqInt nItems);
static sqInt (*primitiveFailFor)(sqInt reasonCode);
static sqInt (*stackValue)(sqInt offset);
#else /* !defined(SQUEAK_BUILTIN_PLUGIN) */
extern sqInt byteSizeOf(sqInt oop);
extern void * firstIndexableField(sqInt oop);
extern sqInt isBytes(sqInt oop);
extern sqInt isOopImmutable(sqInt oop);
extern sqInt methodArgumentCount(void);
extern sqInt methodReturnBool(sqInt boolean);
extern sqInt pop(sqInt nItems);
extern sqInt primitiveFailFor(sqInt reasonCode);
extern sqInt stackValue(sqInt offset);
extern
#endif
struct VirtualMachine* interpreterProxy;

static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"MD5Plugin (i)"
#else
	"MD5Plugin (e)"
#endif
;

EXPORT(const char*)
getModuleName(void)
{
	return moduleName;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	sqInt ok;

	interpreterProxy = anInterpreter;
	ok = ((interpreterProxy->majorVersion()) == (VM_PROXY_MAJOR))
	 && ((interpreterProxy->minorVersion()) >= (VM_PROXY_MINOR));
	if (ok) {
#if !defined(SQUEAK_BUILTIN_PLUGIN)
		byteSizeOf = interpreterProxy->byteSizeOf;
		firstIndexableField = interpreterProxy->firstIndexableField;
		isBytes = interpreterProxy->isBytes;
		isOopImmutable = interpreterProxy->isOopImmutable;
		methodArgumentCount = interpreterProxy->methodArgumentCount;
		methodReturnBool = interpreterProxy->methodReturnBool;
		pop = interpreterProxy->pop;
		primitiveFailFor = interpreterProxy->primitiveFailFor;
		stackValue = interpreterProxy->stackValue;
#endif /* !defined(SQUEAK_BUILTIN_PLUGIN) */
	}
	return ok;
}

static uint32_t
load32(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void
store32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)v;
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

#define MD5_F(x, y, z) (((x) & (y)) | (~(x) & (z)))
#define MD5_G(x, y, z) (((x) & (z)) | ((y) & ~(z)))
#define MD5_H(x, y, z) ((x) ^ (y) ^ (z))
#define MD5_I(x, y, z) ((y) ^ ((x) | ~(z)))
#define MD5_ROTL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))
#define MD5_STEP(f, a, b, c, d, x, t, s) \
	do { (a) += f((b), (c), (d)) + (x) + (uint32_t)(t); (a) = MD5_ROTL((a), (s)) + (b); } while (0)

/* The transform of RFC 1321, section 3.4: one 64-byte block into the state
 * (four little-endian words). */
static void
md5Transform(const unsigned char *block, unsigned char *state)
{
	uint32_t x[16];
	uint32_t a, b, c, d;
	int i;

	for (i = 0; i < 16; i++)
		x[i] = load32(block + 4 * i);
	a = load32(state);
	b = load32(state + 4);
	c = load32(state + 8);
	d = load32(state + 12);

	MD5_STEP(MD5_F, a, b, c, d, x[ 0], 0xd76aa478,  7);
	MD5_STEP(MD5_F, d, a, b, c, x[ 1], 0xe8c7b756, 12);
	MD5_STEP(MD5_F, c, d, a, b, x[ 2], 0x242070db, 17);
	MD5_STEP(MD5_F, b, c, d, a, x[ 3], 0xc1bdceee, 22);
	MD5_STEP(MD5_F, a, b, c, d, x[ 4], 0xf57c0faf,  7);
	MD5_STEP(MD5_F, d, a, b, c, x[ 5], 0x4787c62a, 12);
	MD5_STEP(MD5_F, c, d, a, b, x[ 6], 0xa8304613, 17);
	MD5_STEP(MD5_F, b, c, d, a, x[ 7], 0xfd469501, 22);
	MD5_STEP(MD5_F, a, b, c, d, x[ 8], 0x698098d8,  7);
	MD5_STEP(MD5_F, d, a, b, c, x[ 9], 0x8b44f7af, 12);
	MD5_STEP(MD5_F, c, d, a, b, x[10], 0xffff5bb1, 17);
	MD5_STEP(MD5_F, b, c, d, a, x[11], 0x895cd7be, 22);
	MD5_STEP(MD5_F, a, b, c, d, x[12], 0x6b901122,  7);
	MD5_STEP(MD5_F, d, a, b, c, x[13], 0xfd987193, 12);
	MD5_STEP(MD5_F, c, d, a, b, x[14], 0xa679438e, 17);
	MD5_STEP(MD5_F, b, c, d, a, x[15], 0x49b40821, 22);

	MD5_STEP(MD5_G, a, b, c, d, x[ 1], 0xf61e2562,  5);
	MD5_STEP(MD5_G, d, a, b, c, x[ 6], 0xc040b340,  9);
	MD5_STEP(MD5_G, c, d, a, b, x[11], 0x265e5a51, 14);
	MD5_STEP(MD5_G, b, c, d, a, x[ 0], 0xe9b6c7aa, 20);
	MD5_STEP(MD5_G, a, b, c, d, x[ 5], 0xd62f105d,  5);
	MD5_STEP(MD5_G, d, a, b, c, x[10], 0x02441453,  9);
	MD5_STEP(MD5_G, c, d, a, b, x[15], 0xd8a1e681, 14);
	MD5_STEP(MD5_G, b, c, d, a, x[ 4], 0xe7d3fbc8, 20);
	MD5_STEP(MD5_G, a, b, c, d, x[ 9], 0x21e1cde6,  5);
	MD5_STEP(MD5_G, d, a, b, c, x[14], 0xc33707d6,  9);
	MD5_STEP(MD5_G, c, d, a, b, x[ 3], 0xf4d50d87, 14);
	MD5_STEP(MD5_G, b, c, d, a, x[ 8], 0x455a14ed, 20);
	MD5_STEP(MD5_G, a, b, c, d, x[13], 0xa9e3e905,  5);
	MD5_STEP(MD5_G, d, a, b, c, x[ 2], 0xfcefa3f8,  9);
	MD5_STEP(MD5_G, c, d, a, b, x[ 7], 0x676f02d9, 14);
	MD5_STEP(MD5_G, b, c, d, a, x[12], 0x8d2a4c8a, 20);

	MD5_STEP(MD5_H, a, b, c, d, x[ 5], 0xfffa3942,  4);
	MD5_STEP(MD5_H, d, a, b, c, x[ 8], 0x8771f681, 11);
	MD5_STEP(MD5_H, c, d, a, b, x[11], 0x6d9d6122, 16);
	MD5_STEP(MD5_H, b, c, d, a, x[14], 0xfde5380c, 23);
	MD5_STEP(MD5_H, a, b, c, d, x[ 1], 0xa4beea44,  4);
	MD5_STEP(MD5_H, d, a, b, c, x[ 4], 0x4bdecfa9, 11);
	MD5_STEP(MD5_H, c, d, a, b, x[ 7], 0xf6bb4b60, 16);
	MD5_STEP(MD5_H, b, c, d, a, x[10], 0xbebfbc70, 23);
	MD5_STEP(MD5_H, a, b, c, d, x[13], 0x289b7ec6,  4);
	MD5_STEP(MD5_H, d, a, b, c, x[ 0], 0xeaa127fa, 11);
	MD5_STEP(MD5_H, c, d, a, b, x[ 3], 0xd4ef3085, 16);
	MD5_STEP(MD5_H, b, c, d, a, x[ 6], 0x04881d05, 23);
	MD5_STEP(MD5_H, a, b, c, d, x[ 9], 0xd9d4d039,  4);
	MD5_STEP(MD5_H, d, a, b, c, x[12], 0xe6db99e5, 11);
	MD5_STEP(MD5_H, c, d, a, b, x[15], 0x1fa27cf8, 16);
	MD5_STEP(MD5_H, b, c, d, a, x[ 2], 0xc4ac5665, 23);

	MD5_STEP(MD5_I, a, b, c, d, x[ 0], 0xf4292244,  6);
	MD5_STEP(MD5_I, d, a, b, c, x[ 7], 0x432aff97, 10);
	MD5_STEP(MD5_I, c, d, a, b, x[14], 0xab9423a7, 15);
	MD5_STEP(MD5_I, b, c, d, a, x[ 5], 0xfc93a039, 21);
	MD5_STEP(MD5_I, a, b, c, d, x[12], 0x655b59c3,  6);
	MD5_STEP(MD5_I, d, a, b, c, x[ 3], 0x8f0ccc92, 10);
	MD5_STEP(MD5_I, c, d, a, b, x[10], 0xffeff47d, 15);
	MD5_STEP(MD5_I, b, c, d, a, x[ 1], 0x85845dd1, 21);
	MD5_STEP(MD5_I, a, b, c, d, x[ 8], 0x6fa87e4f,  6);
	MD5_STEP(MD5_I, d, a, b, c, x[15], 0xfe2ce6e0, 10);
	MD5_STEP(MD5_I, c, d, a, b, x[ 6], 0xa3014314, 15);
	MD5_STEP(MD5_I, b, c, d, a, x[13], 0x4e0811a1, 21);
	MD5_STEP(MD5_I, a, b, c, d, x[ 4], 0xf7537e82,  6);
	MD5_STEP(MD5_I, d, a, b, c, x[11], 0xbd3af235, 10);
	MD5_STEP(MD5_I, c, d, a, b, x[ 2], 0x2ad7d2bb, 15);
	MD5_STEP(MD5_I, b, c, d, a, x[ 9], 0xeb86d391, 21);

	store32(state, load32(state) + a);
	store32(state + 4, load32(state + 4) + b);
	store32(state + 8, load32(state + 8) + c);
	store32(state + 12, load32(state + 12) + d);
}

/* The bytes of a ByteArray of exactly n bytes that may be written, or 0
 * after failing the primitive. */
static unsigned char *
writableBytes(sqInt oop, sqInt n)
{
	if (!isBytes(oop) || byteSizeOf(oop) != n) {
		primitiveFailFor(PrimErrBadArgument);
		return 0;
	}
	if (isOopImmutable(oop)) {
		primitiveFailFor(PrimErrNoModification);
		return 0;
	}
	return (unsigned char *)firstIndexableField(oop);
}

/* MD5 class>>#isPluginAvailable: true. */
EXPORT(void)
primitivePluginAvailable(void)
{
	if (methodArgumentCount() != 0) {
		primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	methodReturnBool(1);
}

/* primInitializeState: aByteArray (16 bytes): the initial state of RFC 1321. */
EXPORT(void)
primitiveInitializeState(void)
{
	unsigned char *state;

	if (methodArgumentCount() != 1) {
		primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	if (!(state = writableBytes(stackValue(0), 16)))
		return;
	store32(state, 0x67452301);
	store32(state + 4, 0xefcdab89);
	store32(state + 8, 0x98badcfe);
	store32(state + 12, 0x10325476);
	pop(1);
}

/* MD5>>#primProcessBuffer: aByteArray (64 bytes) withState: s (16 bytes):
 * one block into the state, which is changed in place. */
EXPORT(void)
primitiveProcessBufferWithState(void)
{
	sqInt bufferOop;
	unsigned char *state;

	if (methodArgumentCount() != 2) {
		primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	bufferOop = stackValue(1);
	if (!isBytes(bufferOop) || byteSizeOf(bufferOop) != 64) {
		primitiveFailFor(PrimErrBadArgument);
		return;
	}
	if (!(state = writableBytes(stackValue(0), 16)))
		return;
	md5Transform((const unsigned char *)firstIndexableField(bufferOop), state);
	pop(2);
}

/* primDecodeState: aByteArray (16 bytes): the state is kept as little-endian
 * words, which are already the bytes of the digest: nothing to do. */
EXPORT(void)
primitiveDecodeState(void)
{
	if (methodArgumentCount() != 1) {
		primitiveFailFor(PrimErrBadNumArgs);
		return;
	}
	if (!writableBytes(stackValue(0), 16))
		return;
	pop(1);
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "MD5Plugin";
void* MD5Plugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "primitiveDecodeState\000\000", (void*)primitiveDecodeState},
	{(void*)_m, "primitiveInitializeState\000\000", (void*)primitiveInitializeState},
	{(void*)_m, "primitivePluginAvailable\000\377", (void*)primitivePluginAvailable},
	{(void*)_m, "primitiveProcessBufferWithState\000\000", (void*)primitiveProcessBufferWithState},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{NULL, NULL, NULL}
};

#else /* ifdef SQ_BUILTIN_PLUGIN */

/* The primitives read the contents of their arguments themselves: depth 0,
 * as Slang counts it (the forwarders of the arguments are followed when one
 * fails). */
EXPORT(signed char) primitiveDecodeStateAccessorDepth = 0;
EXPORT(signed char) primitiveInitializeStateAccessorDepth = 0;
EXPORT(signed char) primitiveProcessBufferWithStateAccessorDepth = 0;

#endif /* ifdef SQ_BUILTIN_PLUGIN */
