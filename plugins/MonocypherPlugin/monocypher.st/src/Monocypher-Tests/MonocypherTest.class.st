"
SUnit test suite for MonocypherPlugin including official RFC 7693 (BLAKE2b),
RFC 7748 (X25519), RFC 8032 (Ed25519), XChaCha20-Poly1305 AEAD, Argon2i,
constant-time equality, and secure wipe.
"
Class {
	#name : 'MonocypherTest',
	#superclass : 'TestCase',
	#category : 'Monocypher-Tests',
	#package : 'Monocypher-Tests'
}

{ #category : 'tests' }
MonocypherTest >> testAeadRoundTripAndTamperDetection [

	| key nonce ad pt locked ct mac opened tampered |
	key := ByteArray new: 32 withAll: 16r42.
	nonce := ByteArray new: 24 withAll: 16r24.
	ad := 'header-v1' asByteArray.
	pt := 'Secret Pharo payload for XChaCha20-Poly1305!' asByteArray.

	locked := Monocypher aeadLock: pt ad: ad key: key nonce: nonce.
	ct := locked first.
	mac := locked second.
	self assert: ct size equals: pt size.
	self assert: mac size equals: 16.
	self deny: ct equals: pt.

	opened := Monocypher aeadUnlock: ct mac: mac ad: ad key: key nonce: nonce.
	self assert: opened equals: pt.

	"Tampering ciphertext, mac, or AD must reject (return nil)"
	tampered := ct copy.
	tampered at: 1 put: ((tampered at: 1) bitXor: 1).
	self assert: (Monocypher aeadUnlock: tampered mac: mac ad: ad key: key nonce: nonce) isNil.
	self assert: (Monocypher aeadUnlock: ct mac: mac ad: 'wrong-ad' asByteArray key: key nonce: nonce) isNil
]

{ #category : 'tests' }
MonocypherTest >> testArgon2id [

	| k1 k2 |
	k1 := Monocypher
		      argon2Password: 'correct horse battery staple' asByteArray
		      salt: '1234567890123456' asByteArray
		      algorithm: 2
		      blocks: 64
		      iterations: 2
		      length: 32.
	k2 := Monocypher
		      argon2Password: 'correct horse battery staple' asByteArray
		      salt: '1234567890123456' asByteArray
		      algorithm: 2
		      blocks: 64
		      iterations: 2
		      length: 32.
	self assert: k1 size equals: 32.
	self assert: k1 equals: k2
]

{ #category : 'tests' }
MonocypherTest >> testBlake2bRfc7693Vector [

	| digest expected |
	"RFC 7693 Appendix A: BLAKE2b-512('abc')"
	digest := Monocypher blake2b: 'abc' asByteArray.
	expected := ByteArray readHexFrom:
		            'ba80a53f981c4d0d6a2797b69f12f6e94c212f14685ac4b74b12bb6fdbffa2d17d87c5392aab792dc252d5de4533cc9518d38aa8dbf1925ab92386edd4009923'.
	self assert: digest equals: expected
]

{ #category : 'tests' }
MonocypherTest >> testConstantTimeEqualsAndWipe [

	| a b |
	a := ByteArray new: 32 withAll: 16rAB.
	b := ByteArray new: 32 withAll: 16rAB.
	self assert: (Monocypher constantTimeEquals: a with: b).
	b at: 32 put: 16rAC.
	self deny: (Monocypher constantTimeEquals: a with: b).
	self assert: (Monocypher wipe: a).
	self assert: (a allSatisfy: [ :byte | byte = 0 ])
]

{ #category : 'tests' }
MonocypherTest >> testEd25519Rfc8032Vector1 [

	| seed seedBefore pair sk pk sig expectedPk expectedSig |
	"RFC 8032 Section 7.1 TEST 1 (empty message)"
	seed := ByteArray readHexFrom: '9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60'.
	seedBefore := seed copy.
	pair := Monocypher ed25519KeyPairFromSeed: seed.
	self assert: seed equals: seedBefore. "Caller seed must not be mutated!"
	sk := pair first.
	pk := pair second.
	expectedPk := ByteArray readHexFrom: 'd75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a'.
	self assert: pk equals: expectedPk.

	sig := Monocypher ed25519Sign: sk message: ByteArray new.
	expectedSig := ByteArray readHexFrom:
		               'e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b'.
	self assert: sig equals: expectedSig.
	self assert: (Monocypher ed25519Check: sig publicKey: pk message: ByteArray new).
	self deny: (Monocypher ed25519Check: sig publicKey: pk message: 'tampered' asByteArray)
]

{ #category : 'tests' }
MonocypherTest >> testInfo [

	| info |
	info := Monocypher info.
	self assert: info first equals: 1.
	self assert: (info second beginsWith: 'MonocypherPlugin')
]

{ #category : 'tests' }
MonocypherTest >> testX25519Rfc7748KeyExchange [

	| aliceSk alicePk bobSk bobPk sharedA sharedB expectedShared |
	"RFC 7748 Section 6.1"
	aliceSk := ByteArray readHexFrom: '77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a'.
	bobSk := ByteArray readHexFrom: '5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb'.
	alicePk := Monocypher x25519PublicKeyFromSecret: aliceSk.
	bobPk := Monocypher x25519PublicKeyFromSecret: bobSk.
	self assert: alicePk equals: (ByteArray readHexFrom: '8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a').
	self assert: bobPk equals: (ByteArray readHexFrom: 'de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f').

	sharedA := Monocypher x25519SharedSecret: aliceSk publicKey: bobPk.
	sharedB := Monocypher x25519SharedSecret: bobSk publicKey: alicePk.
	expectedShared := ByteArray readHexFrom: '4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742'.
	self assert: sharedA equals: expectedShared.
	self assert: sharedB equals: expectedShared
]

{ #category : 'tests' }
MonocypherTest >> testWipeRejectsNonByteArrayAndEd25519RejectsCorruptedPublicHalf [
	"Regression tests for H1 (primitiveWipe must reject CompiledMethod/Symbol) and M7 (Ed25519 sign double-public-key oracle)."

	| seed pair sk badSk |
	self should: [ Monocypher wipe: (Object >> #yourself) ] raise: Error.
	self should: [ Monocypher wipe: #doNotWipe ] raise: Error.

	seed := ByteArray new: 32 withAll: 16r42.
	pair := Monocypher ed25519KeyPairFromSeed: seed.
	sk := pair first.
	badSk := sk copy.
	badSk at: 33 put: ((badSk at: 33) bitXor: 16rFF).
	self should: [ Monocypher ed25519Sign: 'hello' secretKey: badSk ] raise: Error
]
