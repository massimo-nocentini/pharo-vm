/* Utf8ProcPlugin.c - Unicode normalization, grapheme cluster breaks, display
 * width, casefolding, and properties backed by utf8proc 2.12.0.
 *
 * Complements SimdUTFPlugin; works both natively (libUtf8ProcPlugin) and on
 * WebAssembly (Emscripten SQUEAK_BUILTIN_PLUGIN). Pure C99, zero external deps.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sqConfig.h"
#include "virtualMachine.h"
#include "sqPlatformSpecific.h"
#include "utf8proc.h"

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

#define U8P_PROTOCOL_VERSION 1

static struct VirtualMachine *interpreterProxy;
static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"Utf8ProcPlugin (i)";
#else
	"Utf8ProcPlugin (e)";
#endif

static int
extractBytes(sqInt oop, const uint8_t **outPtr, size_t *outLen)
{
	if (!interpreterProxy->isBytes(oop)) {
		return 0;
	}
	*outPtr = (const uint8_t *)interpreterProxy->firstIndexableField(oop);
	*outLen = (size_t)interpreterProxy->byteSizeOf(oop);
	return 1;
}

static sqInt
makeByteArray(const uint8_t *data, size_t len)
{
	sqInt oop = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classByteArray(), (sqInt)len);
	if (!oop) {
		return 0;
	}
	if (len > 0 && data) {
		memcpy(interpreterProxy->firstIndexableField(oop), data, len);
	}
	return oop;
}

static sqInt
makeByteString(const char *s)
{
	size_t len = strlen(s);
	sqInt oop = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classString(), (sqInt)len);
	if (!oop) {
		return 0;
	}
	if (len > 0) {
		memcpy(interpreterProxy->firstIndexableField(oop), s, len);
	}
	return oop;
}

EXPORT(const char *)
getModuleName(void)
{
	return moduleName;
}

EXPORT(sqInt)
setInterpreter(struct VirtualMachine *anInterpreter)
{
	sqInt ok = anInterpreter->majorVersion() == VM_PROXY_MAJOR;
	if (!ok) {
		return 0;
	}
	ok = anInterpreter->minorVersion() >= VM_PROXY_MINOR;
	if (ok) {
		interpreterProxy = anInterpreter;
	}
	return ok;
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

/* 1. primitiveInfo (0 args) -> #(1 'Utf8ProcPlugin' versionStr unicodeVersionStr) */
EXPORT(sqInt)
primitiveInfo(void)
{
	if (interpreterProxy->methodArgumentCount() != 0) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt arr = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classArray(), 4);
	if (!arr) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(
		0, arr, interpreterProxy->integerObjectOf(U8P_PROTOCOL_VERSION));

	interpreterProxy->pushRemappableOop(arr);
	sqInt nameOop = makeByteString("Utf8ProcPlugin");
	arr = interpreterProxy->popRemappableOop();
	if (!nameOop) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	interpreterProxy->storePointerofObjectwithValue(1, arr, nameOop);

	interpreterProxy->pushRemappableOop(arr);
	sqInt verOop = makeByteString(utf8proc_version());
	arr = interpreterProxy->popRemappableOop();
	if (!verOop) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	interpreterProxy->storePointerofObjectwithValue(2, arr, verOop);

	interpreterProxy->pushRemappableOop(arr);
	sqInt uniOop = makeByteString(utf8proc_unicode_version());
	arr = interpreterProxy->popRemappableOop();
	if (!uniOop) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	interpreterProxy->storePointerofObjectwithValue(3, arr, uniOop);

	return interpreterProxy->methodReturnValue(arr);
}

/* 2. primitiveNormalize (2 args: utf8Bytes, formCode 0..5) -> ByteArray
 *    0 = NFC, 1 = NFD, 2 = NFKC, 3 = NFKD, 4 = NFKC_Casefold, 5 = Casefold */
EXPORT(sqInt)
primitiveNormalize(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt formOop = interpreterProxy->stackValue(0);
	sqInt srcOop  = interpreterProxy->stackValue(1);
	if (!interpreterProxy->isIntegerObject(formOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	const uint8_t *srcPtr = NULL;
	size_t srcLen = 0;
	if (!extractBytes(srcOop, &srcPtr, &srcLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt form = interpreterProxy->integerValueOf(formOop);
	utf8proc_option_t opts;
	switch (form) {
		case 0: opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_COMPOSE); break;
		case 1: opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_DECOMPOSE); break;
		case 2: opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_COMPAT); break;
		case 3: opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_DECOMPOSE | UTF8PROC_COMPAT); break;
		case 4: opts = (utf8proc_option_t)(UTF8PROC_STABLE | UTF8PROC_COMPOSE | UTF8PROC_COMPAT | UTF8PROC_CASEFOLD | UTF8PROC_IGNORE); break;
		case 5: opts = (utf8proc_option_t)(UTF8PROC_CASEFOLD); break;
		default: return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	utf8proc_uint8_t *dst = NULL;
	utf8proc_ssize_t outLen = utf8proc_map(
		(const utf8proc_uint8_t *)srcPtr, (utf8proc_ssize_t)srcLen, &dst, opts);
	if (outLen < 0) {
		utf8proc_free(dst);
		return interpreterProxy->primitiveFailFor(
			outLen == UTF8PROC_ERROR_NOMEM ? PrimErrNoCMemory : PrimErrBadArgument);
	}
	sqInt res = makeByteArray((const uint8_t *)dst, (size_t)outLen);
	utf8proc_free(dst);
	if (!res) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(res);
}

/* 3. primitiveMapWithOptions (2 args: utf8Bytes, optionsBitmask) -> ByteArray */
EXPORT(sqInt)
primitiveMapWithOptions(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt optsOop = interpreterProxy->stackValue(0);
	sqInt srcOop  = interpreterProxy->stackValue(1);
	if (!interpreterProxy->isIntegerObject(optsOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	const uint8_t *srcPtr = NULL;
	size_t srcLen = 0;
	if (!extractBytes(srcOop, &srcPtr, &srcLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt rawOpts = interpreterProxy->integerValueOf(optsOop);
	/* Reject UTF8PROC_NULLTERM since we pass explicit byte length */
	rawOpts &= ~(sqInt)UTF8PROC_NULLTERM;
	utf8proc_uint8_t *dst = NULL;
	utf8proc_ssize_t outLen = utf8proc_map(
		(const utf8proc_uint8_t *)srcPtr, (utf8proc_ssize_t)srcLen,
		&dst, (utf8proc_option_t)rawOpts);
	if (outLen < 0) {
		utf8proc_free(dst);
		return interpreterProxy->primitiveFailFor(
			outLen == UTF8PROC_ERROR_NOMEM ? PrimErrNoCMemory : PrimErrBadArgument);
	}
	sqInt res = makeByteArray((const uint8_t *)dst, (size_t)outLen);
	utf8proc_free(dst);
	if (!res) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(res);
}

/* 4. primitiveGraphemeBreaks (1 arg: utf8Bytes) -> Array of 1-based byte start offsets */
EXPORT(sqInt)
primitiveGraphemeBreaks(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *srcPtr = NULL;
	size_t srcLen = 0;
	if (!extractBytes(interpreterProxy->stackValue(0), &srcPtr, &srcLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	if (srcLen == 0) {
		sqInt empty = interpreterProxy->instantiateClassindexableSize(
			interpreterProxy->classArray(), 0);
		if (!empty) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
		return interpreterProxy->methodReturnValue(empty);
	}

	/* Pass 1: validate UTF-8 and count grapheme clusters */
	size_t count = 0;
	size_t pos = 0;
	utf8proc_int32_t prevCp = -1;
	utf8proc_int32_t state = 0;
	while (pos < srcLen) {
		utf8proc_int32_t cp = 0;
		utf8proc_ssize_t step = utf8proc_iterate(
			(const utf8proc_uint8_t *)(srcPtr + pos), (utf8proc_ssize_t)(srcLen - pos), &cp);
		if (step <= 0) {
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
		if (prevCp < 0 || utf8proc_grapheme_break_stateful(prevCp, cp, &state)) {
			count++;
		}
		prevCp = cp;
		pos += (size_t)step;
	}

	sqInt arr = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classArray(), (sqInt)count);
	if (!arr) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	/* Re-read srcPtr after potential GC during allocation! */
	srcPtr = (const uint8_t *)interpreterProxy->firstIndexableField(interpreterProxy->stackValue(0));

	/* Pass 2: record 1-based byte offsets */
	size_t idx = 0;
	pos = 0;
	prevCp = -1;
	state = 0;
	while (pos < srcLen) {
		utf8proc_int32_t cp = 0;
		utf8proc_ssize_t step = utf8proc_iterate(
			(const utf8proc_uint8_t *)(srcPtr + pos), (utf8proc_ssize_t)(srcLen - pos), &cp);
		if (step <= 0) {
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
		if (prevCp < 0 || utf8proc_grapheme_break_stateful(prevCp, cp, &state)) {
			interpreterProxy->storePointerofObjectwithValue(
				(sqInt)idx++, arr, interpreterProxy->integerObjectOf((sqInt)(pos + 1)));
		}
		prevCp = cp;
		pos += (size_t)step;
	}
	return interpreterProxy->methodReturnValue(arr);
}

/* 5. primitiveGraphemeCount (1 arg: utf8Bytes) -> SmallInteger */
EXPORT(sqInt)
primitiveGraphemeCount(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *srcPtr = NULL;
	size_t srcLen = 0;
	if (!extractBytes(interpreterProxy->stackValue(0), &srcPtr, &srcLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	size_t count = 0;
	size_t pos = 0;
	utf8proc_int32_t prevCp = -1;
	utf8proc_int32_t state = 0;
	while (pos < srcLen) {
		utf8proc_int32_t cp = 0;
		utf8proc_ssize_t step = utf8proc_iterate(
			(const utf8proc_uint8_t *)(srcPtr + pos), (utf8proc_ssize_t)(srcLen - pos), &cp);
		if (step <= 0) {
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
		if (prevCp < 0 || utf8proc_grapheme_break_stateful(prevCp, cp, &state)) {
			count++;
		}
		prevCp = cp;
		pos += (size_t)step;
	}
	return interpreterProxy->methodReturnInteger((sqInt)count);
}

/* 6. primitiveDisplayWidth (1 arg: utf8Bytes) -> SmallInteger */
EXPORT(sqInt)
primitiveDisplayWidth(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *srcPtr = NULL;
	size_t srcLen = 0;
	if (!extractBytes(interpreterProxy->stackValue(0), &srcPtr, &srcLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	int64_t width = 0;
	size_t pos = 0;
	while (pos < srcLen) {
		utf8proc_int32_t cp = 0;
		utf8proc_ssize_t step = utf8proc_iterate(
			(const utf8proc_uint8_t *)(srcPtr + pos), (utf8proc_ssize_t)(srcLen - pos), &cp);
		if (step <= 0) {
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
		int w = utf8proc_charwidth(cp);
		if (w > 0) {
			width += w;
		}
		pos += (size_t)step;
	}
	return interpreterProxy->methodReturnInteger((sqInt)width);
}

/* 7. primitiveCodepointInfo (1 arg: codepoint) ->
 *    #(categoryString charWidth lowerCp upperCp titleCp isLower isUpper isAmbiguousWidth) */
EXPORT(sqInt)
primitiveCodepointInfo(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt cpOop = interpreterProxy->stackValue(0);
	if (!interpreterProxy->isIntegerObject(cpOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt rawCp = interpreterProxy->integerValueOf(cpOop);
	if (rawCp < 0 || rawCp > 0x10FFFF || !utf8proc_codepoint_valid((utf8proc_int32_t)rawCp)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	utf8proc_int32_t cp = (utf8proc_int32_t)rawCp;
	const char *catStr = utf8proc_category_string(cp);
	int width = utf8proc_charwidth(cp);
	utf8proc_int32_t lo = utf8proc_tolower(cp);
	utf8proc_int32_t up = utf8proc_toupper(cp);
	utf8proc_int32_t ti = utf8proc_totitle(cp);
	int isLo = utf8proc_islower(cp);
	int isUp = utf8proc_isupper(cp);
	int isAmb = utf8proc_charwidth_ambiguous(cp) ? 1 : 0;

	sqInt arr = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classArray(), 8);
	if (!arr) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);

	interpreterProxy->pushRemappableOop(arr);
	sqInt catOop = makeByteString(catStr ? catStr : "Cn");
	arr = interpreterProxy->popRemappableOop();
	if (!catOop) return interpreterProxy->primitiveFailFor(PrimErrNoMemory);

	interpreterProxy->storePointerofObjectwithValue(0, arr, catOop);
	interpreterProxy->storePointerofObjectwithValue(1, arr, interpreterProxy->integerObjectOf(width));
	interpreterProxy->storePointerofObjectwithValue(2, arr, interpreterProxy->integerObjectOf(lo));
	interpreterProxy->storePointerofObjectwithValue(3, arr, interpreterProxy->integerObjectOf(up));
	interpreterProxy->storePointerofObjectwithValue(4, arr, interpreterProxy->integerObjectOf(ti));
	interpreterProxy->storePointerofObjectwithValue(
		5, arr, isLo ? interpreterProxy->trueObject() : interpreterProxy->falseObject());
	interpreterProxy->storePointerofObjectwithValue(
		6, arr, isUp ? interpreterProxy->trueObject() : interpreterProxy->falseObject());
	interpreterProxy->storePointerofObjectwithValue(
		7, arr, isAmb ? interpreterProxy->trueObject() : interpreterProxy->falseObject());

	return interpreterProxy->methodReturnValue(arr);
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "Utf8ProcPlugin";
void* Utf8ProcPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveCodepointInfo\000\000", (void*)primitiveCodepointInfo},
	{(void*)_m, "primitiveDisplayWidth\000\000", (void*)primitiveDisplayWidth},
	{(void*)_m, "primitiveGraphemeBreaks\000\000", (void*)primitiveGraphemeBreaks},
	{(void*)_m, "primitiveGraphemeCount\000\000", (void*)primitiveGraphemeCount},
	{(void*)_m, "primitiveInfo\000\000", (void*)primitiveInfo},
	{(void*)_m, "primitiveMapWithOptions\000\000", (void*)primitiveMapWithOptions},
	{(void*)_m, "primitiveNormalize\000\000", (void*)primitiveNormalize},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* SQUEAK_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveCodepointInfoAccessorDepth = 0;
EXPORT(signed char) primitiveDisplayWidthAccessorDepth = 0;
EXPORT(signed char) primitiveGraphemeBreaksAccessorDepth = 0;
EXPORT(signed char) primitiveGraphemeCountAccessorDepth = 0;
EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitiveMapWithOptionsAccessorDepth = 0;
EXPORT(signed char) primitiveNormalizeAccessorDepth = 0;

#endif /* SQUEAK_BUILTIN_PLUGIN */
