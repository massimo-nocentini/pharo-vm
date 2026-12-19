"
Smalltalk interface to Utf8ProcPlugin (utf8proc 2.12.0 Unicode normalization,
casefolding, UAX #29 grapheme cluster breaks, display width, and codepoint
properties — complementing SimdUTF). Works identically natively and on Wasm.
"
Class {
	#name : 'Utf8Proc',
	#superclass : 'Object',
	#category : 'Utf8Proc',
	#package : 'Utf8Proc'
}

{ #category : 'normalization' }
Utf8Proc class >> casefold: aStringOrUtf8Bytes [

	^ (self normalizeBytes: aStringOrUtf8Bytes utf8Encoded form: 5) utf8Decoded
]

{ #category : 'primitives' }
Utf8Proc class >> codepointInfo: codepointInteger [
	<primitive: 'primitiveCodepointInfo' module: 'Utf8ProcPlugin'>
	self primitiveFailed
]

{ #category : 'width' }
Utf8Proc class >> displayWidth: aStringOrUtf8Bytes [

	| bytes |
	bytes := aStringOrUtf8Bytes isString
		         ifTrue: [ aStringOrUtf8Bytes utf8Encoded ]
		         ifFalse: [ aStringOrUtf8Bytes ].
	^ self primitiveDisplayWidth: bytes
]

{ #category : 'graphemes' }
Utf8Proc class >> graphemeBreaks: aStringOrUtf8Bytes [

	| bytes |
	bytes := aStringOrUtf8Bytes isString
		         ifTrue: [ aStringOrUtf8Bytes utf8Encoded ]
		         ifFalse: [ aStringOrUtf8Bytes ].
	^ self primitiveGraphemeBreaks: bytes
]

{ #category : 'graphemes' }
Utf8Proc class >> graphemeClusters: aString [

	| bytes breaks result n |
	bytes := aString utf8Encoded.
	breaks := self primitiveGraphemeBreaks: bytes.
	n := breaks size.
	result := Array new: n.
	1 to: n do: [ :i |
		| start stop |
		start := breaks at: i.
		stop := i < n
			        ifTrue: [ (breaks at: i + 1) - 1 ]
			        ifFalse: [ bytes size ].
		result at: i put: (bytes copyFrom: start to: stop) utf8Decoded ].
	^ result
]

{ #category : 'graphemes' }
Utf8Proc class >> graphemeCount: aStringOrUtf8Bytes [

	| bytes |
	bytes := aStringOrUtf8Bytes isString
		         ifTrue: [ aStringOrUtf8Bytes utf8Encoded ]
		         ifFalse: [ aStringOrUtf8Bytes ].
	^ self primitiveGraphemeCount: bytes
]

{ #category : 'primitives' }
Utf8Proc class >> info [
	<primitive: 'primitiveInfo' module: 'Utf8ProcPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Utf8Proc class >> mapBytes: utf8Bytes options: optionsBitmask [
	<primitive: 'primitiveMapWithOptions' module: 'Utf8ProcPlugin'>
	self primitiveFailed
]

{ #category : 'normalization' }
Utf8Proc class >> nfc: aString [

	^ (self normalizeBytes: aString utf8Encoded form: 0) utf8Decoded
]

{ #category : 'normalization' }
Utf8Proc class >> nfd: aString [

	^ (self normalizeBytes: aString utf8Encoded form: 1) utf8Decoded
]

{ #category : 'normalization' }
Utf8Proc class >> nfkc: aString [

	^ (self normalizeBytes: aString utf8Encoded form: 2) utf8Decoded
]

{ #category : 'normalization' }
Utf8Proc class >> nfkcCasefold: aString [

	^ (self normalizeBytes: aString utf8Encoded form: 4) utf8Decoded
]

{ #category : 'normalization' }
Utf8Proc class >> nfkd: aString [

	^ (self normalizeBytes: aString utf8Encoded form: 3) utf8Decoded
]

{ #category : 'primitives' }
Utf8Proc class >> normalizeBytes: utf8Bytes form: formCode [
	<primitive: 'primitiveNormalize' module: 'Utf8ProcPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Utf8Proc class >> primitiveDisplayWidth: utf8Bytes [
	<primitive: 'primitiveDisplayWidth' module: 'Utf8ProcPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Utf8Proc class >> primitiveGraphemeBreaks: utf8Bytes [
	<primitive: 'primitiveGraphemeBreaks' module: 'Utf8ProcPlugin'>
	self primitiveFailed
]

{ #category : 'primitives' }
Utf8Proc class >> primitiveGraphemeCount: utf8Bytes [
	<primitive: 'primitiveGraphemeCount' module: 'Utf8ProcPlugin'>
	self primitiveFailed
]
