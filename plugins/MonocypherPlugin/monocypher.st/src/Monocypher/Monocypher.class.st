"
Smalltalk interface to MonocypherPlugin (Monocypher 4.0.2 modern cryptography).
Supports BLAKE2b (unkeyed & keyed), XChaCha20-Poly1305 AEAD, X25519 key exchange,
Ed25519 signatures, SHA-512, Argon2i/d/id KDF, constant-time equality, and secure wipe.
Works identically natively and on WebAssembly.
"
Class {
	#name : 'Monocypher',
	#superclass : 'Object',
	#category : 'Monocypher',
	#package : 'Monocypher'
}

{ #category : 'primitives' }
Monocypher class >> aeadLock: plaintextBytes ad: adBytesOrNil key: key32 nonce: nonce24 [
	<primitive: 'primitiveAeadLock' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> aeadUnlock: ciphertextBytes mac: mac16 ad: adBytesOrNil key: key32 nonce: nonce24 [
	<primitive: 'primitiveAeadUnlock' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> argon2Password: passwordBytes salt: saltBytes algorithm: algoCode blocks: nbBlocks iterations: nbIterations length: outSize [
	"algoCode: 0 = Argon2d, 1 = Argon2i, 2 = Argon2id."
	<primitive: 'primitiveArgon2' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> blake2b: inputBytes [

	^ self blake2b: inputBytes key: nil length: 64
]

{ #category : 'primitives' }
Monocypher class >> blake2b: inputBytes key: keyBytesOrNil length: outSize [
	<primitive: 'primitiveBlake2b' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> constantTimeEquals: bytesA with: bytesB [
	<primitive: 'primitiveConstantTimeEquals' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> ed25519Check: signature64 publicKey: publicKey32 message: messageBytes [
	<primitive: 'primitiveEd25519Check' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> ed25519KeyPairFromSeed: seed32 [
	<primitive: 'primitiveEd25519KeyPair' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> ed25519Sign: secretKey64 message: messageBytes [
	<primitive: 'primitiveEd25519Sign' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> info [
	<primitive: 'primitiveInfo' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> sha512: messageBytes [
	<primitive: 'primitiveSha512' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> wipe: mutableByteArray [
	<primitive: 'primitiveWipe' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> x25519PublicKeyFromSecret: secret32 [
	<primitive: 'primitiveX25519PublicKey' module: 'MonocypherPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Monocypher class >> x25519SharedSecret: yourSecret32 publicKey: theirPublic32 [
	<primitive: 'primitiveX25519' module: 'MonocypherPlugin'>
	self primitiveFailed
]
