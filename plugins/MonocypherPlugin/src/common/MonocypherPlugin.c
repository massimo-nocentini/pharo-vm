/* MonocypherPlugin.c - Modern cryptography plugin backed by Monocypher 4.0.3.
 *
 * Works both natively (shared library libMonocypherPlugin) and on WebAssembly
 * (Emscripten SQUEAK_BUILTIN_PLUGIN). Pure C99, zero external dependencies.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sqConfig.h"
#include "virtualMachine.h"
#include "sqPlatformSpecific.h"
#include "monocypher.h"
#include "monocypher-ed25519.h"

#ifdef SQUEAK_BUILTIN_PLUGIN
# undef EXPORT
# define EXPORT(returnType) static returnType
#endif

#ifndef PHARO_MONOCYPHER_VERSION_STR
# define PHARO_MONOCYPHER_VERSION_STR "MonocypherPlugin 4.0.3"
#endif

#define MC_PROTOCOL_VERSION 1
#define MC_MAX_ARGON2_BLOCKS 262144U /* 256 MiB safety cap */

static struct VirtualMachine *interpreterProxy;
static const char *moduleName =
#ifdef SQUEAK_BUILTIN_PLUGIN
	"MonocypherPlugin (i)";
#else
	"MonocypherPlugin (e)";
#endif

static int
extractBytePtr(sqInt oop, const uint8_t **outPtr, size_t *outLen)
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

/* 1. primitiveInfo (0 args) -> #(1 'MonocypherPlugin 4.0.3') */
EXPORT(sqInt)
primitiveInfo(void)
{
	if (interpreterProxy->methodArgumentCount() != 0) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt arr = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classArray(), 2);
	if (!arr) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(
		0, arr, interpreterProxy->integerObjectOf(MC_PROTOCOL_VERSION));
	interpreterProxy->pushRemappableOop(arr);
	sqInt ver = makeByteString(PHARO_MONOCYPHER_VERSION_STR);
	arr = interpreterProxy->popRemappableOop();
	if (!ver) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(1, arr, ver);
	return interpreterProxy->methodReturnValue(arr);
}

/* 2. primitiveBlake2b (3 args: input, keyOrNil, outSize) -> ByteArray */
EXPORT(sqInt)
primitiveBlake2b(void)
{
	if (interpreterProxy->methodArgumentCount() != 3) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt outSizeOop = interpreterProxy->stackValue(0);
	sqInt keyOop = interpreterProxy->stackValue(1);
	sqInt inOop = interpreterProxy->stackValue(2);
	if (!interpreterProxy->isIntegerObject(outSizeOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt outSize = interpreterProxy->integerValueOf(outSizeOop);
	if (outSize < 1 || outSize > 64) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	const uint8_t *inPtr = NULL, *keyPtr = NULL;
	size_t inLen = 0, keyLen = 0;
	if (!extractBytePtr(inOop, &inPtr, &inLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	if (keyOop != interpreterProxy->nilObject()) {
		if (!extractBytePtr(keyOop, &keyPtr, &keyLen) || keyLen > 64) {
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
	}
	uint8_t digest[64];
	if (keyLen > 0) {
		crypto_blake2b_keyed(digest, (size_t)outSize, keyPtr, keyLen, inPtr, inLen);
	} else {
		crypto_blake2b(digest, (size_t)outSize, inPtr, inLen);
	}
	sqInt res = makeByteArray(digest, (size_t)outSize);
	crypto_wipe(digest, sizeof(digest));
	if (!res) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(res);
}

/* 3. primitiveAeadLock (4 args: plaintext, adOrNil, key32, nonce24) -> #(ciphertext mac16) */
EXPORT(sqInt)
primitiveAeadLock(void)
{
	if (interpreterProxy->methodArgumentCount() != 4) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt nonceOop = interpreterProxy->stackValue(0);
	sqInt keyOop   = interpreterProxy->stackValue(1);
	sqInt adOop    = interpreterProxy->stackValue(2);
	sqInt ptOop    = interpreterProxy->stackValue(3);

	const uint8_t *ptPtr = NULL, *adPtr = NULL, *keyPtr = NULL, *noncePtr = NULL;
	size_t ptLen = 0, adLen = 0, keyLen = 0, nonceLen = 0;
	if (!extractBytePtr(ptOop, &ptPtr, &ptLen)
	 || !extractBytePtr(keyOop, &keyPtr, &keyLen) || keyLen != 32
	 || !extractBytePtr(nonceOop, &noncePtr, &nonceLen) || nonceLen != 24) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	if (adOop != interpreterProxy->nilObject()) {
		if (!extractBytePtr(adOop, &adPtr, &adLen)) {
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
	}

	uint8_t *ctBuf = ptLen > 0 ? (uint8_t *)malloc(ptLen) : NULL;
	if (ptLen > 0 && !ctBuf) {
		return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	}
	uint8_t mac[16];
	crypto_aead_lock(ctBuf, mac, keyPtr, noncePtr, adPtr, adLen, ptPtr, ptLen);

	sqInt arr = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classArray(), 2);
	if (!arr) {
		free(ctBuf);
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	interpreterProxy->pushRemappableOop(arr);
	sqInt ctOop = makeByteArray(ctBuf, ptLen);
	free(ctBuf);
	arr = interpreterProxy->popRemappableOop();
	if (!ctOop) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(0, arr, ctOop);

	interpreterProxy->pushRemappableOop(arr);
	sqInt macOop = makeByteArray(mac, 16);
	arr = interpreterProxy->popRemappableOop();
	if (!macOop) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(1, arr, macOop);
	return interpreterProxy->methodReturnValue(arr);
}

/* 4. primitiveAeadUnlock (5 args: ciphertext, mac16, adOrNil, key32, nonce24) -> plaintext or nil */
EXPORT(sqInt)
primitiveAeadUnlock(void)
{
	if (interpreterProxy->methodArgumentCount() != 5) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt nonceOop = interpreterProxy->stackValue(0);
	sqInt keyOop   = interpreterProxy->stackValue(1);
	sqInt adOop    = interpreterProxy->stackValue(2);
	sqInt macOop   = interpreterProxy->stackValue(3);
	sqInt ctOop    = interpreterProxy->stackValue(4);

	const uint8_t *ctPtr = NULL, *macPtr = NULL, *adPtr = NULL, *keyPtr = NULL, *noncePtr = NULL;
	size_t ctLen = 0, macLen = 0, adLen = 0, keyLen = 0, nonceLen = 0;
	if (!extractBytePtr(ctOop, &ctPtr, &ctLen)
	 || !extractBytePtr(macOop, &macPtr, &macLen) || macLen != 16
	 || !extractBytePtr(keyOop, &keyPtr, &keyLen) || keyLen != 32
	 || !extractBytePtr(nonceOop, &noncePtr, &nonceLen) || nonceLen != 24) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	if (adOop != interpreterProxy->nilObject()) {
		if (!extractBytePtr(adOop, &adPtr, &adLen)) {
			return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
		}
	}

	uint8_t *ptBuf = ctLen > 0 ? (uint8_t *)malloc(ctLen) : NULL;
	if (ctLen > 0 && !ptBuf) {
		return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	}
	int rc = crypto_aead_unlock(ptBuf, macPtr, keyPtr, noncePtr, adPtr, adLen, ctPtr, ctLen);
	if (rc != 0) {
		if (ptBuf) {
			crypto_wipe(ptBuf, ctLen);
			free(ptBuf);
		}
		return interpreterProxy->methodReturnValue(interpreterProxy->nilObject());
	}
	sqInt ptOop = makeByteArray(ptBuf, ctLen);
	if (ptBuf) {
		crypto_wipe(ptBuf, ctLen);
		free(ptBuf);
	}
	if (!ptOop) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(ptOop);
}

/* 5. primitiveX25519PublicKey (1 arg: secret32) -> ByteArray(32) */
EXPORT(sqInt)
primitiveX25519PublicKey(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *skPtr = NULL;
	size_t skLen = 0;
	if (!extractBytePtr(interpreterProxy->stackValue(0), &skPtr, &skLen) || skLen != 32) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	uint8_t pk[32];
	crypto_x25519_public_key(pk, skPtr);
	sqInt res = makeByteArray(pk, 32);
	if (!res) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(res);
}

/* 6. primitiveX25519 (2 args: yourSecret32, theirPublic32) -> ByteArray(32) */
EXPORT(sqInt)
primitiveX25519(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *skPtr = NULL, *pkPtr = NULL;
	size_t skLen = 0, pkLen = 0;
	if (!extractBytePtr(interpreterProxy->stackValue(1), &skPtr, &skLen) || skLen != 32
	 || !extractBytePtr(interpreterProxy->stackValue(0), &pkPtr, &pkLen) || pkLen != 32) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	uint8_t shared[32];
	crypto_x25519(shared, skPtr, pkPtr);
	sqInt res = makeByteArray(shared, 32);
	crypto_wipe(shared, sizeof(shared));
	if (!res) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(res);
}

/* 7. primitiveEd25519KeyPair (1 arg: seed32) -> #(secretKey64 publicKey32) */
EXPORT(sqInt)
primitiveEd25519KeyPair(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *seedPtr = NULL;
	size_t seedLen = 0;
	if (!extractBytePtr(interpreterProxy->stackValue(0), &seedPtr, &seedLen) || seedLen != 32) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	uint8_t seedCopy[32], sk[64], pk[32];
	memcpy(seedCopy, seedPtr, 32);
	crypto_ed25519_key_pair(sk, pk, seedCopy);
	crypto_wipe(seedCopy, sizeof(seedCopy));

	sqInt arr = interpreterProxy->instantiateClassindexableSize(
		interpreterProxy->classArray(), 2);
	if (!arr) {
		crypto_wipe(sk, sizeof(sk));
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	interpreterProxy->pushRemappableOop(arr);
	sqInt skOop = makeByteArray(sk, 64);
	crypto_wipe(sk, sizeof(sk));
	arr = interpreterProxy->popRemappableOop();
	if (!skOop) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(0, arr, skOop);

	interpreterProxy->pushRemappableOop(arr);
	sqInt pkOop = makeByteArray(pk, 32);
	arr = interpreterProxy->popRemappableOop();
	if (!pkOop) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	interpreterProxy->storePointerofObjectwithValue(1, arr, pkOop);
	return interpreterProxy->methodReturnValue(arr);
}

/* 8. primitiveEd25519Sign (2 args: secretKey64, message) -> ByteArray(64) */
EXPORT(sqInt)
primitiveEd25519Sign(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *skPtr = NULL, *msgPtr = NULL;
	size_t skLen = 0, msgLen = 0;
	if (!extractBytePtr(interpreterProxy->stackValue(1), &skPtr, &skLen) || skLen != 64
	 || !extractBytePtr(interpreterProxy->stackValue(0), &msgPtr, &msgLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	uint8_t seedCopy[32], derivedSk[64], derivedPk[32];
	memcpy(seedCopy, skPtr, 32);
	crypto_ed25519_key_pair(derivedSk, derivedPk, seedCopy);
	int pkMatches = (crypto_verify32(derivedPk, skPtr + 32) == 0);
	if (!pkMatches) {
		crypto_wipe(derivedSk, sizeof(derivedSk));
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	uint8_t sig[64];
	crypto_ed25519_sign(sig, derivedSk, msgPtr, msgLen);
	crypto_wipe(derivedSk, sizeof(derivedSk));
	sqInt res = makeByteArray(sig, 64);
	if (!res) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(res);
}

/* 9. primitiveEd25519Check (3 args: signature64, publicKey32, message) -> Boolean */
EXPORT(sqInt)
primitiveEd25519Check(void)
{
	if (interpreterProxy->methodArgumentCount() != 3) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *sigPtr = NULL, *pkPtr = NULL, *msgPtr = NULL;
	size_t sigLen = 0, pkLen = 0, msgLen = 0;
	if (!extractBytePtr(interpreterProxy->stackValue(2), &sigPtr, &sigLen) || sigLen != 64
	 || !extractBytePtr(interpreterProxy->stackValue(1), &pkPtr, &pkLen) || pkLen != 32
	 || !extractBytePtr(interpreterProxy->stackValue(0), &msgPtr, &msgLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	int rc = crypto_ed25519_check(sigPtr, pkPtr, msgPtr, msgLen);
	return interpreterProxy->methodReturnBool(rc == 0 ? 1 : 0);
}

/* 10. primitiveSha512 (1 arg: message) -> ByteArray(64) */
EXPORT(sqInt)
primitiveSha512(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *msgPtr = NULL;
	size_t msgLen = 0;
	if (!extractBytePtr(interpreterProxy->stackValue(0), &msgPtr, &msgLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	uint8_t hash[64];
	crypto_sha512(hash, msgPtr, msgLen);
	sqInt res = makeByteArray(hash, 64);
	if (!res) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(res);
}

/* 11. primitiveArgon2 (6 args: password, salt, algo(0=d,1=i,2=id), nbBlocks, nbIterations, outSize) -> ByteArray */
EXPORT(sqInt)
primitiveArgon2(void)
{
	if (interpreterProxy->methodArgumentCount() != 6) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt outSizeOop = interpreterProxy->stackValue(0);
	sqInt itersOop   = interpreterProxy->stackValue(1);
	sqInt blocksOop  = interpreterProxy->stackValue(2);
	sqInt algoOop    = interpreterProxy->stackValue(3);
	sqInt saltOop    = interpreterProxy->stackValue(4);
	sqInt passOop    = interpreterProxy->stackValue(5);

	if (!interpreterProxy->isIntegerObject(outSizeOop)
	 || !interpreterProxy->isIntegerObject(itersOop)
	 || !interpreterProxy->isIntegerObject(blocksOop)
	 || !interpreterProxy->isIntegerObject(algoOop)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	sqInt outSize = interpreterProxy->integerValueOf(outSizeOop);
	sqInt iters   = interpreterProxy->integerValueOf(itersOop);
	sqInt blocks  = interpreterProxy->integerValueOf(blocksOop);
	sqInt algo    = interpreterProxy->integerValueOf(algoOop);

	if (outSize < 4 || outSize > 1024
	 || iters < 1 || iters > 10000
	 || blocks < 8 || (uint64_t)blocks > MC_MAX_ARGON2_BLOCKS
	 || algo < 0 || algo > 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}

	const uint8_t *passPtr = NULL, *saltPtr = NULL;
	size_t passLen = 0, saltLen = 0;
	if (!extractBytePtr(passOop, &passPtr, &passLen) || passLen > UINT32_MAX
	 || !extractBytePtr(saltOop, &saltPtr, &saltLen) || saltLen < 8 || saltLen > UINT32_MAX) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}

	uint32_t algoConst = (algo == 0) ? CRYPTO_ARGON2_D
	                   : ((algo == 1) ? CRYPTO_ARGON2_I : CRYPTO_ARGON2_ID);
	size_t workBytes = (size_t)blocks * 1024U;
	void *workArea = malloc(workBytes);
	if (!workArea) {
		return interpreterProxy->primitiveFailFor(PrimErrNoCMemory);
	}

	uint8_t outBuf[1024];
	crypto_argon2_config cfg = { algoConst, (uint32_t)blocks, (uint32_t)iters, 1U };
	crypto_argon2_inputs inp = { passPtr, saltPtr, (uint32_t)passLen, (uint32_t)saltLen };
	crypto_argon2(outBuf, (uint32_t)outSize, workArea, cfg, inp, crypto_argon2_no_extras);
	crypto_wipe(workArea, workBytes);
	free(workArea);

	sqInt res = makeByteArray(outBuf, (size_t)outSize);
	crypto_wipe(outBuf, (size_t)outSize);
	if (!res) {
		return interpreterProxy->primitiveFailFor(PrimErrNoMemory);
	}
	return interpreterProxy->methodReturnValue(res);
}

/* 12. primitiveConstantTimeEquals (2 args: bytesA, bytesB) -> Boolean */
EXPORT(sqInt)
primitiveConstantTimeEquals(void)
{
	if (interpreterProxy->methodArgumentCount() != 2) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	const uint8_t *aPtr = NULL, *bPtr = NULL;
	size_t aLen = 0, bLen = 0;
	if (!extractBytePtr(interpreterProxy->stackValue(1), &aPtr, &aLen)
	 || !extractBytePtr(interpreterProxy->stackValue(0), &bPtr, &bLen)) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	if (aLen != bLen) {
		return interpreterProxy->methodReturnBool(0);
	}
	if (aLen == 16) return interpreterProxy->methodReturnBool(crypto_verify16(aPtr, bPtr) == 0 ? 1 : 0);
	if (aLen == 32) return interpreterProxy->methodReturnBool(crypto_verify32(aPtr, bPtr) == 0 ? 1 : 0);
	if (aLen == 64) return interpreterProxy->methodReturnBool(crypto_verify64(aPtr, bPtr) == 0 ? 1 : 0);
	volatile uint8_t diff = 0;
	for (size_t i = 0; i < aLen; i++) {
		diff |= (uint8_t)(aPtr[i] ^ bPtr[i]);
	}
	return interpreterProxy->methodReturnBool(diff == 0 ? 1 : 0);
}

/* 13. primitiveWipe (1 arg: mutableByteArray) -> true */
EXPORT(sqInt)
primitiveWipe(void)
{
	if (interpreterProxy->methodArgumentCount() != 1) {
		return interpreterProxy->primitiveFailFor(PrimErrBadNumArgs);
	}
	sqInt oop = interpreterProxy->stackValue(0);
	/* Strictly accept mutable ByteArray only (never CompiledMethod, Symbol, or LargeInteger!) */
	if (interpreterProxy->fetchClassOf(oop) != interpreterProxy->classByteArray()) {
		return interpreterProxy->primitiveFailFor(PrimErrBadArgument);
	}
	if (interpreterProxy->isOopImmutable(oop)) {
		return interpreterProxy->primitiveFailFor(PrimErrNoModification);
	}
	uint8_t *ptr = (uint8_t *)interpreterProxy->firstIndexableField(oop);
	size_t len = (size_t)interpreterProxy->byteSizeOf(oop);
	if (len > 0) {
		crypto_wipe(ptr, len);
	}
	return interpreterProxy->methodReturnBool(1);
}

#ifdef SQUEAK_BUILTIN_PLUGIN

static char _m[] = "MonocypherPlugin";
void* MonocypherPlugin_exports[][3] = {
	{(void*)_m, "getModuleName", (void*)getModuleName},
	{(void*)_m, "initialiseModule", (void*)initialiseModule},
	{(void*)_m, "primitiveAeadLock\000\000", (void*)primitiveAeadLock},
	{(void*)_m, "primitiveAeadUnlock\000\000", (void*)primitiveAeadUnlock},
	{(void*)_m, "primitiveArgon2\000\000", (void*)primitiveArgon2},
	{(void*)_m, "primitiveBlake2b\000\000", (void*)primitiveBlake2b},
	{(void*)_m, "primitiveConstantTimeEquals\000\000", (void*)primitiveConstantTimeEquals},
	{(void*)_m, "primitiveEd25519Check\000\000", (void*)primitiveEd25519Check},
	{(void*)_m, "primitiveEd25519KeyPair\000\000", (void*)primitiveEd25519KeyPair},
	{(void*)_m, "primitiveEd25519Sign\000\000", (void*)primitiveEd25519Sign},
	{(void*)_m, "primitiveInfo\000\000", (void*)primitiveInfo},
	{(void*)_m, "primitiveSha512\000\000", (void*)primitiveSha512},
	{(void*)_m, "primitiveWipe\000\000", (void*)primitiveWipe},
	{(void*)_m, "primitiveX25519\000\000", (void*)primitiveX25519},
	{(void*)_m, "primitiveX25519PublicKey\000\000", (void*)primitiveX25519PublicKey},
	{(void*)_m, "setInterpreter", (void*)setInterpreter},
	{(void*)_m, "shutdownModule", (void*)shutdownModule},
	{NULL, NULL, NULL}
};

#else /* SQUEAK_BUILTIN_PLUGIN */

EXPORT(signed char) primitiveAeadLockAccessorDepth = 0;
EXPORT(signed char) primitiveAeadUnlockAccessorDepth = 0;
EXPORT(signed char) primitiveArgon2AccessorDepth = 0;
EXPORT(signed char) primitiveBlake2bAccessorDepth = 0;
EXPORT(signed char) primitiveConstantTimeEqualsAccessorDepth = 0;
EXPORT(signed char) primitiveEd25519CheckAccessorDepth = 0;
EXPORT(signed char) primitiveEd25519KeyPairAccessorDepth = 0;
EXPORT(signed char) primitiveEd25519SignAccessorDepth = 0;
EXPORT(signed char) primitiveInfoAccessorDepth = 0;
EXPORT(signed char) primitiveSha512AccessorDepth = 0;
EXPORT(signed char) primitiveWipeAccessorDepth = 0;
EXPORT(signed char) primitiveX25519AccessorDepth = 0;
EXPORT(signed char) primitiveX25519PublicKeyAccessorDepth = 0;

#endif /* SQUEAK_BUILTIN_PLUGIN */
