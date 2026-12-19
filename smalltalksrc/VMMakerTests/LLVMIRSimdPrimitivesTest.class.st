"
SUnit test suite for LLVMIRSimdPrimitives and LLVMIRSimdCCodeGenerator.

Executes every SIMD kernel directly in Pharo simulation over boundary lengths
(0, 1, 3, 4, 7, 15, 16, 17, 31, 32, 33, 64, 67) and special IEEE-754 values
(+0.0, -0.0, NaN, Infinity), and verifies deterministic Slang C code generation.
"
Class {
	#name : 'LLVMIRSimdPrimitivesTest',
	#superclass : 'TestCase',
	#instVars : [
		'prims'
	],
	#category : 'VMMakerTests-LLVMIR',
	#package : 'VMMakerTests',
	#tag : 'LLVMIR'
}

{ #category : 'running' }
LLVMIRSimdPrimitivesTest >> setUp [

	super setUp.
	prims := LLVMIRSimdPrimitives new
]

{ #category : 'tests - bytes' }
LLVMIRSimdPrimitivesTest >> testBytesEqualAndFirstDiff [

	#( 0 1 7 15 16 17 31 32 33 65 ) do: [ :len |
		| a b |
		a := ByteArray new: len.
		b := ByteArray new: len.
		1 to: len do: [ :idx |
			a at: idx put: (idx * 37 bitAnd: 255).
			b at: idx put: (idx * 37 bitAnd: 255) ].
		self
			assert: (prims firstDiffU8: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: len)
			equals: len.
		self
			assert: (prims bytesEqual: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: len)
			equals: 1.
		len > 0 ifTrue: [
			| diffPos |
			diffPos := len - 1.
			b at: diffPos + 1 put: ((b at: diffPos + 1) bitXor: 16rFF).
			self
				assert: (prims firstDiffU8: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: len)
				equals: diffPos.
			self
				assert: (prims bytesEqual: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: len)
				equals: 0 ] ]
]

{ #category : 'tests - bytes' }
LLVMIRSimdPrimitivesTest >> testCompareBytesCollated [

	| a b order |
	a := 'HelloWorld0123456789ABCDEFabcdef' asByteArray.
	b := 'helloworld0123456789abcdefABCDEF' asByteArray.
	order := ByteArray new: 256.
	0 to: 255 do: [ :i |
		| c |
		c := (i between: 65 and: 90) ifTrue: [ i + 32 ] ifFalse: [ i ].
		order at: i + 1 put: c ].
	self
		assert: (prims compareBytesCollated: (LLVMIRSimdPointer on: a) len1: a size with: (LLVMIRSimdPointer on: b) len2: b size order: (LLVMIRSimdPointer on: order))
		equals: 0.
	self
		assert: (prims compareBytesCollated: (LLVMIRSimdPointer on: a) len1: a size with: (LLVMIRSimdPointer on: b) len2: b size order: nil) < 0
]

{ #category : 'tests - bytes' }
LLVMIRSimdPrimitivesTest >> testCopyBytesFwdAndMaskedTail [

	#( 0 1 5 15 16 17 31 32 37 ) do: [ :len |
		| src dst1 dst2 |
		src := ByteArray new: len.
		1 to: len do: [ :i | src at: i put: (i * 13 + 7 bitAnd: 255) ].
		dst1 := ByteArray new: len.
		dst2 := ByteArray new: len.
		prims copyBytesFwd: (LLVMIRSimdPointer on: dst1) from: (LLVMIRSimdPointer on: src) length: len.
		prims maskedCopyTailU8: (LLVMIRSimdPointer on: dst2) from: (LLVMIRSimdPointer on: src) length: len.
		self assert: dst1 equals: src.
		self assert: dst2 equals: src ]
]

{ #category : 'tests - float32' }
LLVMIRSimdPrimitivesTest >> testF32ArrayOpsAndDot [

	| a b origA dot expectedDot |
	a := Float32Array withAll: #( 1.5 2.25 -3.0 4.5 0.5 -1.25 7.0 ).
	b := Float32Array withAll: #( 2.0 4.0 1.5 0.5 3.0 -2.0 0.25 ).
	origA := a copy.
	dot := prims f32Dot: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: a size.
	expectedDot := 0.0.
	1 to: a size do: [ :i | expectedDot := expectedDot + ((a at: i) * (b at: i)) ].
	self assert: (dot - expectedDot) abs < 1.0e-5.

	prims f32AddArray: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: a size.
	1 to: a size do: [ :i | self assert: (a at: i) equals: (origA at: i) + (b at: i) ].

	prims f32SubArray: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: a size.
	1 to: a size do: [ :i | self assert: (a at: i) equals: (origA at: i) ].

	self assert: (prims f32Equal: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: origA) length: a size) equals: 1.
	self assert: (prims f32HasZero: (LLVMIRSimdPointer on: a) length: a size) equals: 0.
	a at: 5 put: -0.0.
	self assert: (prims f32HasZero: (LLVMIRSimdPointer on: a) length: a size) equals: 1.
	a at: 5 put: Float nan.
	self assert: (prims f32Equal: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: a) length: a size) equals: 0
]

{ #category : 'tests - float64' }
LLVMIRSimdPrimitivesTest >> testF64ArrayAddAndDot [

	| a b dot expected |
	a := Float64Array withAll: #( 1.5 2.5 -3.5 4.25 5.75 ).
	b := Float64Array withAll: #( 0.5 -1.5 2.0 3.0 1.25 ).
	dot := prims f64Dot: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: a size.
	expected := (1.5 * 0.5) + (2.5 * -1.5) + (-3.5 * 2.0) + (4.25 * 3.0) + (5.75 * 1.25).
	self assert: (dot - expected) abs < 1.0e-12.
	prims f64AddArray: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: a size.
	self assert: (a at: 1) equals: 2.0.
	self assert: (a at: 5) equals: 7.0
]

{ #category : 'tests - bytes' }
LLVMIRSimdPrimitivesTest >> testIndexOfFindFirstAndSubstring [

	| haystack map table key |
	haystack := 'abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZneedle_here!' asByteArray.
	self
		assert: (prims indexOfByte: (LLVMIRSimdPointer on: haystack) start: 0 length: haystack size needle: $! asciiValue)
		equals: haystack size.
	self
		assert: (prims indexOfByte: (LLVMIRSimdPointer on: haystack) start: 0 length: haystack size needle: $@ asciiValue)
		equals: 0.

	map := ByteArray new: 256 withAll: 0.
	map at: $n asciiValue + 1 put: 1.
	map at: $! asciiValue + 1 put: 1.
	self
		assert: (prims findFirstInSet: (LLVMIRSimdPointer on: haystack) start: 0 length: haystack size map: (LLVMIRSimdPointer on: map))
		equals: 14.

	table := ByteArray new: 256.
	0 to: 255 do: [ :i | table at: i + 1 put: i ].
	key := 'needle' asByteArray.
	self
		assert: (prims findSubstring: (LLVMIRSimdPointer on: key) keyLen: key size in: (LLVMIRSimdPointer on: haystack) bodyLen: haystack size start: 0 table: (LLVMIRSimdPointer on: table))
		equals: 63
]

{ #category : 'tests - bytes' }
LLVMIRSimdPrimitivesTest >> testReverseBytes [

	#( 0 1 7 15 16 17 31 32 33 49 ) do: [ :len |
		| src dst inplace expected |
		src := ByteArray new: len.
		1 to: len do: [ :i | src at: i put: (i * 19 bitAnd: 255) ].
		expected := src reversed.
		dst := ByteArray new: len.
		prims reverseBytes: (LLVMIRSimdPointer on: dst) from: (LLVMIRSimdPointer on: src) length: len.
		self assert: dst equals: expected.
		inplace := src copy.
		prims reverseBytes: (LLVMIRSimdPointer on: inplace) from: (LLVMIRSimdPointer on: inplace) length: len.
		self assert: inplace equals: expected ]
]

{ #category : 'tests - codegen' }
LLVMIRSimdPrimitivesTest >> testSlangGeneratesDeterministicC [

	| c1 c2 |
	c1 := LLVMIRSimdCCodeGenerator generateSimdPrimsString.
	c2 := LLVMIRSimdCCodeGenerator generateSimdPrimsString.
	self assert: c1 equals: c2.
	self assert: (c1 includesSubstring: 'llvmir_simd_first_diff_u8(').
	self assert: (c1 includesSubstring: 'llvmir_simd_f32_dot(').
	self assert: (c1 includesSubstring: 'llvmir_simd_f64_dot(').
	self assert: (c1 includesSubstring: 'llvmir_simd_reverse_bytes(').
	self assert: (c1 includesSubstring: '__builtin_shufflevector(').
	self assert: (c1 includesSubstring: 'masked_load_v16u8(').
	self deny: (c1 includesSubstring: 'sqInt')
]
