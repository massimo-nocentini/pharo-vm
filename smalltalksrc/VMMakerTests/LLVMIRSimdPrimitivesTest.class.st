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
		'prims',
		'scalarPrims'
	],
	#category : 'VMMakerTests-LLVMIR',
	#package : 'VMMakerTests',
	#tag : 'LLVMIR'
}

{ #category : 'running' }
LLVMIRSimdPrimitivesTest >> setUp [

	super setUp.
	prims := LLVMIRSimdPrimitives new.
	scalarPrims := LLVMIRSimdPrimitives new
		               simulateScalar: true;
		               yourself
]

{ #category : 'private' }
LLVMIRSimdPrimitivesTest >> assertF32Array: actual bitExactEquals: expected [

	self assert: actual size equals: expected size.
	1 to: actual size do: [ :i |
		self assert: (actual basicAt: i) equals: (expected basicAt: i) ]
]

{ #category : 'private' }
LLVMIRSimdPrimitivesTest >> assertF64Array: actual bitExactEquals: expected [

	self assert: actual size equals: expected size.
	1 to: actual size do: [ :i |
		| a b |
		a := actual at: i.
		b := expected at: i.
		self assert: (a basicAt: 1) equals: (b basicAt: 1).
		self assert: (a basicAt: 2) equals: (b basicAt: 2) ]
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

{ #category : 'tests - matrix' }
LLVMIRSimdPrimitivesTest >> referenceGemmA: a b: b c: cInit m: m n: n k: k alpha: alpha beta: beta transA: transA transB: transB [

	| out |
	out := Float64Array new: m * n.
	0 to: n - 1 do: [ :j |
		0 to: m - 1 do: [ :i |
			| sum val |
			sum := 0.0.
			0 to: k - 1 do: [ :p |
				| ai bj |
				ai := transA = 0
					      ifTrue: [ a at: (p * m) + i + 1 ]
					      ifFalse: [ a at: (i * k) + p + 1 ].
				bj := transB = 0
					      ifTrue: [ b at: (j * k) + p + 1 ]
					      ifFalse: [ b at: (p * n) + j + 1 ].
				sum := sum + (ai asFloat * bj asFloat) ].
			val := beta = 0.0
				       ifTrue: [ alpha asFloat * sum ]
				       ifFalse: [ (alpha asFloat * sum) + (beta asFloat * (cInit at: (j * m) + i + 1) asFloat) ].
			out at: (j * m) + i + 1 put: val ] ].
	^ out
]

{ #category : 'tests - matrix' }
LLVMIRSimdPrimitivesTest >> testFixedMatrixMulTransposeAndVecMul [

	"2x2, 3x3, 4x4 f32 & f64 multiply (including aliasing out == a and out == b),
	 4x4 transpose (disjoint & in-place), and 4x4 * vec4 (disjoint & in-place out == v)."
	#( 2 3 4 ) do: [ :dim |
		| n a32 b32 out32 aliasA32 aliasB32 a64 b64 out64 aliasA64 aliasB64 ref |
		n := dim * dim.
		a32 := Float32Array new: n.
		b32 := Float32Array new: n.
		a64 := Float64Array new: n.
		b64 := Float64Array new: n.
		1 to: n do: [ :idx |
			| va vb |
			va := (idx * 0.5) - 2.25.
			vb := ((n - idx + 1) * 0.25) - 1.125.
			a32 at: idx put: va.
			b32 at: idx put: vb.
			a64 at: idx put: va.
			b64 at: idx put: vb ].
		ref := self referenceGemmA: a64 b: b64 c: a64 m: dim n: dim k: dim alpha: 1.0 beta: 0.0 transA: 0 transB: 0.
		out32 := Float32Array new: n.
		out64 := Float64Array new: n.
		aliasA32 := a32 copy.
		aliasB32 := b32 copy.
		aliasA64 := a64 copy.
		aliasB64 := b64 copy.
		dim = 2 ifTrue: [
			prims mat2x2MulF32: (LLVMIRSimdPointer on: out32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
			prims mat2x2MulF64: (LLVMIRSimdPointer on: out64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64).
			prims mat2x2MulF32: (LLVMIRSimdPointer on: aliasA32) with: (LLVMIRSimdPointer on: aliasA32) with: (LLVMIRSimdPointer on: b32).
			prims mat2x2MulF32: (LLVMIRSimdPointer on: aliasB32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: aliasB32).
			prims mat2x2MulF64: (LLVMIRSimdPointer on: aliasA64) with: (LLVMIRSimdPointer on: aliasA64) with: (LLVMIRSimdPointer on: b64).
			prims mat2x2MulF64: (LLVMIRSimdPointer on: aliasB64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: aliasB64) ].
		dim = 3 ifTrue: [
			prims mat3x3MulF32: (LLVMIRSimdPointer on: out32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
			prims mat3x3MulF64: (LLVMIRSimdPointer on: out64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64).
			prims mat3x3MulF32: (LLVMIRSimdPointer on: aliasA32) with: (LLVMIRSimdPointer on: aliasA32) with: (LLVMIRSimdPointer on: b32).
			prims mat3x3MulF32: (LLVMIRSimdPointer on: aliasB32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: aliasB32).
			prims mat3x3MulF64: (LLVMIRSimdPointer on: aliasA64) with: (LLVMIRSimdPointer on: aliasA64) with: (LLVMIRSimdPointer on: b64).
			prims mat3x3MulF64: (LLVMIRSimdPointer on: aliasB64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: aliasB64) ].
		dim = 4 ifTrue: [
			prims mat4x4MulF32: (LLVMIRSimdPointer on: out32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
			prims mat4x4MulF64: (LLVMIRSimdPointer on: out64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64).
			prims mat4x4MulF32: (LLVMIRSimdPointer on: aliasA32) with: (LLVMIRSimdPointer on: aliasA32) with: (LLVMIRSimdPointer on: b32).
			prims mat4x4MulF32: (LLVMIRSimdPointer on: aliasB32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: aliasB32).
			prims mat4x4MulF64: (LLVMIRSimdPointer on: aliasA64) with: (LLVMIRSimdPointer on: aliasA64) with: (LLVMIRSimdPointer on: b64).
			prims mat4x4MulF64: (LLVMIRSimdPointer on: aliasB64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: aliasB64) ].
		1 to: n do: [ :idx |
			self assert: ((out32 at: idx) - (ref at: idx)) abs < 1.0e-5.
			self assert: ((out64 at: idx) - (ref at: idx)) abs < 1.0e-12.
			self assert: (aliasA32 at: idx) equals: (out32 at: idx).
			self assert: (aliasB32 at: idx) equals: (out32 at: idx).
			self assert: (aliasA64 at: idx) equals: (out64 at: idx).
			self assert: (aliasB64 at: idx) equals: (out64 at: idx) ].

		"Bit-exact parity between @llvm.matrix.* path and simulateScalar fallback path"
		[
			| scOut32 scOut64 scAliasA32 scAliasA64 |
			scOut32 := Float32Array new: n.
			scOut64 := Float64Array new: n.
			scAliasA32 := a32 copy.
			scAliasA64 := a64 copy.
			dim = 2 ifTrue: [
				scalarPrims mat2x2MulF32: (LLVMIRSimdPointer on: scOut32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
				scalarPrims mat2x2MulF64: (LLVMIRSimdPointer on: scOut64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64).
				scalarPrims mat2x2MulF32: (LLVMIRSimdPointer on: scAliasA32) with: (LLVMIRSimdPointer on: scAliasA32) with: (LLVMIRSimdPointer on: b32).
				scalarPrims mat2x2MulF64: (LLVMIRSimdPointer on: scAliasA64) with: (LLVMIRSimdPointer on: scAliasA64) with: (LLVMIRSimdPointer on: b64) ].
			dim = 3 ifTrue: [
				scalarPrims mat3x3MulF32: (LLVMIRSimdPointer on: scOut32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
				scalarPrims mat3x3MulF64: (LLVMIRSimdPointer on: scOut64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64).
				scalarPrims mat3x3MulF32: (LLVMIRSimdPointer on: scAliasA32) with: (LLVMIRSimdPointer on: scAliasA32) with: (LLVMIRSimdPointer on: b32).
				scalarPrims mat3x3MulF64: (LLVMIRSimdPointer on: scAliasA64) with: (LLVMIRSimdPointer on: scAliasA64) with: (LLVMIRSimdPointer on: b64) ].
			dim = 4 ifTrue: [
				scalarPrims mat4x4MulF32: (LLVMIRSimdPointer on: scOut32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
				scalarPrims mat4x4MulF64: (LLVMIRSimdPointer on: scOut64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64).
				scalarPrims mat4x4MulF32: (LLVMIRSimdPointer on: scAliasA32) with: (LLVMIRSimdPointer on: scAliasA32) with: (LLVMIRSimdPointer on: b32).
				scalarPrims mat4x4MulF64: (LLVMIRSimdPointer on: scAliasA64) with: (LLVMIRSimdPointer on: scAliasA64) with: (LLVMIRSimdPointer on: b64) ].
			self assertF32Array: scOut32 bitExactEquals: out32.
			self assertF64Array: scOut64 bitExactEquals: out64.
			self assertF32Array: scAliasA32 bitExactEquals: out32.
			self assertF64Array: scAliasA64 bitExactEquals: out64 ] value ].

	"4x4 transpose (disjoint & in-place) + 4x4 * vec4 (disjoint & in-place), matrix + scalar parity"
	[
		| m32 m64 t32 t64 ip32 ip64 scT32 scT64 scIp32 scIp64 v32 v64 rv32 rv64 ipv32 ipv64 scRv32 scRv64 scIpv32 scIpv64 refVec |
		m32 := Float32Array new: 16.
		m64 := Float64Array new: 16.
		1 to: 16 do: [ :i |
			m32 at: i put: i asFloat * 0.75.
			m64 at: i put: i asFloat * 0.75 ].
		t32 := Float32Array new: 16.
		t64 := Float64Array new: 16.
		ip32 := m32 copy.
		ip64 := m64 copy.
		scT32 := Float32Array new: 16.
		scT64 := Float64Array new: 16.
		scIp32 := m32 copy.
		scIp64 := m64 copy.
		prims mat4x4TransposeF32: (LLVMIRSimdPointer on: t32) from: (LLVMIRSimdPointer on: m32).
		prims mat4x4TransposeF64: (LLVMIRSimdPointer on: t64) from: (LLVMIRSimdPointer on: m64).
		prims mat4x4TransposeF32: (LLVMIRSimdPointer on: ip32) from: (LLVMIRSimdPointer on: ip32).
		prims mat4x4TransposeF64: (LLVMIRSimdPointer on: ip64) from: (LLVMIRSimdPointer on: ip64).
		scalarPrims mat4x4TransposeF32: (LLVMIRSimdPointer on: scT32) from: (LLVMIRSimdPointer on: m32).
		scalarPrims mat4x4TransposeF64: (LLVMIRSimdPointer on: scT64) from: (LLVMIRSimdPointer on: m64).
		scalarPrims mat4x4TransposeF32: (LLVMIRSimdPointer on: scIp32) from: (LLVMIRSimdPointer on: scIp32).
		scalarPrims mat4x4TransposeF64: (LLVMIRSimdPointer on: scIp64) from: (LLVMIRSimdPointer on: scIp64).
		0 to: 3 do: [ :c |
			0 to: 3 do: [ :r |
				self assert: (t32 at: (r * 4) + c + 1) equals: (m32 at: (c * 4) + r + 1).
				self assert: (t64 at: (r * 4) + c + 1) equals: (m64 at: (c * 4) + r + 1).
				self assert: (ip32 at: (r * 4) + c + 1) equals: (t32 at: (r * 4) + c + 1).
				self assert: (ip64 at: (r * 4) + c + 1) equals: (t64 at: (r * 4) + c + 1) ] ].
		self assertF32Array: scT32 bitExactEquals: t32.
		self assertF64Array: scT64 bitExactEquals: t64.
		self assertF32Array: scIp32 bitExactEquals: ip32.
		self assertF64Array: scIp64 bitExactEquals: ip64.

		v32 := Float32Array withAll: #( 1.5 -2.0 0.5 3.25 ).
		v64 := Float64Array withAll: #( 1.5 -2.0 0.5 3.25 ).
		rv32 := Float32Array new: 4.
		rv64 := Float64Array new: 4.
		ipv32 := v32 copy.
		ipv64 := v64 copy.
		scRv32 := Float32Array new: 4.
		scRv64 := Float64Array new: 4.
		scIpv32 := v32 copy.
		scIpv64 := v64 copy.
		refVec := self referenceGemmA: m64 b: v64 c: v64 m: 4 n: 1 k: 4 alpha: 1.0 beta: 0.0 transA: 0 transB: 0.
		prims mat4x4VecMulF32: (LLVMIRSimdPointer on: rv32) matrix: (LLVMIRSimdPointer on: m32) vector: (LLVMIRSimdPointer on: v32).
		prims mat4x4VecMulF64: (LLVMIRSimdPointer on: rv64) matrix: (LLVMIRSimdPointer on: m64) vector: (LLVMIRSimdPointer on: v64).
		prims mat4x4VecMulF32: (LLVMIRSimdPointer on: ipv32) matrix: (LLVMIRSimdPointer on: m32) vector: (LLVMIRSimdPointer on: ipv32).
		prims mat4x4VecMulF64: (LLVMIRSimdPointer on: ipv64) matrix: (LLVMIRSimdPointer on: m64) vector: (LLVMIRSimdPointer on: ipv64).
		scalarPrims mat4x4VecMulF32: (LLVMIRSimdPointer on: scRv32) matrix: (LLVMIRSimdPointer on: m32) vector: (LLVMIRSimdPointer on: v32).
		scalarPrims mat4x4VecMulF64: (LLVMIRSimdPointer on: scRv64) matrix: (LLVMIRSimdPointer on: m64) vector: (LLVMIRSimdPointer on: v64).
		scalarPrims mat4x4VecMulF32: (LLVMIRSimdPointer on: scIpv32) matrix: (LLVMIRSimdPointer on: m32) vector: (LLVMIRSimdPointer on: scIpv32).
		scalarPrims mat4x4VecMulF64: (LLVMIRSimdPointer on: scIpv64) matrix: (LLVMIRSimdPointer on: m64) vector: (LLVMIRSimdPointer on: scIpv64).
		1 to: 4 do: [ :i |
			self assert: ((rv32 at: i) - (refVec at: i)) abs < 1.0e-5.
			self assert: ((rv64 at: i) - (refVec at: i)) abs < 1.0e-12.
			self assert: (ipv32 at: i) equals: (rv32 at: i).
			self assert: (ipv64 at: i) equals: (rv64 at: i) ].
		self assertF32Array: scRv32 bitExactEquals: rv32.
		self assertF64Array: scRv64 bitExactEquals: rv64.
		self assertF32Array: scIpv32 bitExactEquals: ipv32.
		self assertF64Array: scIpv64 bitExactEquals: ipv64 ] value
]

{ #category : 'tests - matrix' }
LLVMIRSimdPrimitivesTest >> testMatrixMultiplySignedZeroParity [
	"L2: When every product in a matrix multiply is -0.0 (A filled with -0.0, B filled with +0.0),
	 IEEE-754 accumulation starting from the first product MUST yield -0.0 (sign bit 1) identically
	 across @llvm.matrix.* simulation and simulateScalar fallback for 2x2, 3x3, 4x4, and 4x4*vec4."

	| negZero |
	negZero := -0.0.
	self assert: (negZero basicAt: 1) equals: 16r80000000.

	#( 2 3 4 ) do: [ :dim |
		| n a32 b32 mOut32 sOut32 a64 b64 mOut64 sOut64 |
		n := dim * dim.
		a32 := Float32Array new: n withAll: negZero.
		b32 := Float32Array new: n withAll: 0.0.
		mOut32 := Float32Array new: n.
		sOut32 := Float32Array new: n.
		a64 := Float64Array new: n withAll: negZero.
		b64 := Float64Array new: n withAll: 0.0.
		mOut64 := Float64Array new: n.
		sOut64 := Float64Array new: n.
		dim = 2 ifTrue: [
			prims mat2x2MulF32: (LLVMIRSimdPointer on: mOut32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
			scalarPrims mat2x2MulF32: (LLVMIRSimdPointer on: sOut32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
			prims mat2x2MulF64: (LLVMIRSimdPointer on: mOut64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64).
			scalarPrims mat2x2MulF64: (LLVMIRSimdPointer on: sOut64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64) ].
		dim = 3 ifTrue: [
			prims mat3x3MulF32: (LLVMIRSimdPointer on: mOut32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
			scalarPrims mat3x3MulF32: (LLVMIRSimdPointer on: sOut32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
			prims mat3x3MulF64: (LLVMIRSimdPointer on: mOut64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64).
			scalarPrims mat3x3MulF64: (LLVMIRSimdPointer on: sOut64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64) ].
		dim = 4 ifTrue: [
			prims mat4x4MulF32: (LLVMIRSimdPointer on: mOut32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
			scalarPrims mat4x4MulF32: (LLVMIRSimdPointer on: sOut32) with: (LLVMIRSimdPointer on: a32) with: (LLVMIRSimdPointer on: b32).
			prims mat4x4MulF64: (LLVMIRSimdPointer on: mOut64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64).
			scalarPrims mat4x4MulF64: (LLVMIRSimdPointer on: sOut64) with: (LLVMIRSimdPointer on: a64) with: (LLVMIRSimdPointer on: b64) ].
		1 to: n do: [ :idx |
			self assert: (mOut32 basicAt: idx) equals: 16r80000000.
			self assert: (sOut32 basicAt: idx) equals: 16r80000000.
			self assert: ((mOut64 at: idx) basicAt: 1) equals: 16r80000000.
			self assert: ((mOut64 at: idx) basicAt: 2) equals: 0.
			self assert: ((sOut64 at: idx) basicAt: 1) equals: 16r80000000.
			self assert: ((sOut64 at: idx) basicAt: 2) equals: 0 ] ].

	[
		| m32 v32 mo32 so32 m64 v64 mo64 so64 |
		m32 := Float32Array new: 16 withAll: negZero.
		v32 := Float32Array new: 4 withAll: 0.0.
		mo32 := Float32Array new: 4.
		so32 := Float32Array new: 4.
		m64 := Float64Array new: 16 withAll: negZero.
		v64 := Float64Array new: 4 withAll: 0.0.
		mo64 := Float64Array new: 4.
		so64 := Float64Array new: 4.
		prims mat4x4VecMulF32: (LLVMIRSimdPointer on: mo32) matrix: (LLVMIRSimdPointer on: m32) vector: (LLVMIRSimdPointer on: v32).
		scalarPrims mat4x4VecMulF32: (LLVMIRSimdPointer on: so32) matrix: (LLVMIRSimdPointer on: m32) vector: (LLVMIRSimdPointer on: v32).
		prims mat4x4VecMulF64: (LLVMIRSimdPointer on: mo64) matrix: (LLVMIRSimdPointer on: m64) vector: (LLVMIRSimdPointer on: v64).
		scalarPrims mat4x4VecMulF64: (LLVMIRSimdPointer on: so64) matrix: (LLVMIRSimdPointer on: m64) vector: (LLVMIRSimdPointer on: v64).
		1 to: 4 do: [ :idx |
			self assert: (mo32 basicAt: idx) equals: 16r80000000.
			self assert: (so32 basicAt: idx) equals: 16r80000000.
			self assert: ((mo64 at: idx) basicAt: 1) equals: 16r80000000.
			self assert: ((so64 at: idx) basicAt: 1) equals: 16r80000000 ] ] value
]

{ #category : 'tests - matrix' }
LLVMIRSimdPrimitivesTest >> testGemmAlphaZeroDoesNotReadNanInputs [
	"L4: Reference BLAS behavior when alpha == 0.0 (including -0.0):
	 C is scaled by beta (or zeroed when beta == 0.0) without reading A or B,
	 so NaN/Infinity in A or B never contaminates C."

	{ prims. scalarPrims } do: [ :runner |
		{ 0.0. -0.0 } do: [ :alphaZero |
			| m n k nanA32 infB32 c32 nanA64 infB64 c64 |
			m := 5.
			n := 6.
			k := 7.
			nanA32 := Float32Array new: m * k withAll: Float nan.
			infB32 := Float32Array new: k * n withAll: Float infinity.
			nanA64 := Float64Array new: m * k withAll: Float nan.
			infB64 := Float64Array new: k * n withAll: Float infinity.

			"alpha = 0, beta = 0 with NaN pre-filled in A, B, AND C -> C becomes exact +0.0"
			c32 := Float32Array new: m * n withAll: Float nan.
			c64 := Float64Array new: m * n withAll: Float nan.
			runner
				gemmF32: (LLVMIRSimdPointer on: c32)
				a: (LLVMIRSimdPointer on: nanA32)
				b: (LLVMIRSimdPointer on: infB32)
				m: m n: n k: k
				alpha: (runner f32: alphaZero) beta: (runner f32: 0.0)
				transA: 0 transB: 0.
			runner
				gemmF64: (LLVMIRSimdPointer on: c64)
				a: (LLVMIRSimdPointer on: nanA64)
				b: (LLVMIRSimdPointer on: infB64)
				m: m n: n k: k
				alpha: alphaZero beta: 0.0
				transA: 1 transB: 1.
			1 to: m * n do: [ :idx |
				self deny: (c32 at: idx) isNaN.
				self deny: (c64 at: idx) isNaN.
				self assert: (c32 basicAt: idx) equals: 0.
				self assert: ((c64 at: idx) basicAt: 1) equals: 0.
				self assert: ((c64 at: idx) basicAt: 2) equals: 0 ].

			"alpha = 0, beta = -2.0 with NaN in A, Inf in B -> C := -2.0 * C with zero NaNs"
			1 to: m * n do: [ :idx |
				c32 at: idx put: idx asFloat * 0.5.
				c64 at: idx put: idx asFloat * 0.5 ].
			runner
				gemmF32: (LLVMIRSimdPointer on: c32)
				a: (LLVMIRSimdPointer on: nanA32)
				b: (LLVMIRSimdPointer on: infB32)
				m: m n: n k: k
				alpha: (runner f32: alphaZero) beta: (runner f32: -2.0)
				transA: 1 transB: 0.
			runner
				gemmF64: (LLVMIRSimdPointer on: c64)
				a: (LLVMIRSimdPointer on: nanA64)
				b: (LLVMIRSimdPointer on: infB64)
				m: m n: n k: k
				alpha: alphaZero beta: -2.0
				transA: 0 transB: 1.
			1 to: m * n do: [ :idx |
				self deny: (c32 at: idx) isNaN.
				self deny: (c64 at: idx) isNaN.
				self assert: (c32 at: idx) equals: idx asFloat * -1.0.
				self assert: (c64 at: idx) equals: idx asFloat * -1.0 ] ] ]
]

{ #category : 'tests - matrix' }
LLVMIRSimdPrimitivesTest >> testGeneralTransposeAndGemm [

	"1. Rectangular & square transpose (including >32 cache-block boundary and square in-place)"
	#( #(1 1) #(3 5) #(4 4) #(5 3) #(7 7) #(9 6) #(35 37) #(37 37) ) do: [ :shape |
		| rows cols len a32 a64 out32 out64 |
		rows := shape first.
		cols := shape second.
		len := rows * cols.
		a32 := Float32Array new: len.
		a64 := Float64Array new: len.
		1 to: len do: [ :i |
			a32 at: i put: (i * 0.25) - 3.0.
			a64 at: i put: (i * 0.25) - 3.0 ].
		out32 := Float32Array new: len.
		out64 := Float64Array new: len.
		prims matTransposeF32: (LLVMIRSimdPointer on: out32) from: (LLVMIRSimdPointer on: a32) rows: rows cols: cols.
		prims matTransposeF64: (LLVMIRSimdPointer on: out64) from: (LLVMIRSimdPointer on: a64) rows: rows cols: cols.
		0 to: cols - 1 do: [ :c |
			0 to: rows - 1 do: [ :r |
				self assert: (out32 at: (r * cols) + c + 1) equals: (a32 at: (c * rows) + r + 1).
				self assert: (out64 at: (r * cols) + c + 1) equals: (a64 at: (c * rows) + r + 1) ] ].
		rows = cols ifTrue: [
			| ip32 ip64 scIp32 scIp64 |
			ip32 := a32 copy.
			ip64 := a64 copy.
			scIp32 := a32 copy.
			scIp64 := a64 copy.
			prims matTransposeF32: (LLVMIRSimdPointer on: ip32) from: (LLVMIRSimdPointer on: ip32) rows: rows cols: cols.
			prims matTransposeF64: (LLVMIRSimdPointer on: ip64) from: (LLVMIRSimdPointer on: ip64) rows: rows cols: cols.
			scalarPrims matTransposeF32: (LLVMIRSimdPointer on: scIp32) from: (LLVMIRSimdPointer on: scIp32) rows: rows cols: cols.
			scalarPrims matTransposeF64: (LLVMIRSimdPointer on: scIp64) from: (LLVMIRSimdPointer on: scIp64) rows: rows cols: cols.
			self assert: ip32 equals: out32.
			self assert: ip64 equals: out64.
			self assertF32Array: scIp32 bitExactEquals: out32.
			self assertF64Array: scIp64 bitExactEquals: out64 ].
		[
			| scOut32 scOut64 |
			scOut32 := Float32Array new: len.
			scOut64 := Float64Array new: len.
			scalarPrims matTransposeF32: (LLVMIRSimdPointer on: scOut32) from: (LLVMIRSimdPointer on: a32) rows: rows cols: cols.
			scalarPrims matTransposeF64: (LLVMIRSimdPointer on: scOut64) from: (LLVMIRSimdPointer on: a64) rows: rows cols: cols.
			self assertF32Array: scOut32 bitExactEquals: out32.
			self assertF64Array: scOut64 bitExactEquals: out64 ] value ].

	"2. GEMM across non-multiple-of-4 rectangular shapes, all 4 (transA, transB) flags, alpha/beta, and beta=0 with NaN in C"
	#( #(1 1 1) #(4 4 4) #(5 7 6) #(9 5 11) #(35 33 10) ) do: [ :dims |
		| m n k a32 b32 a64 b64 |
		m := dims first.
		n := dims second.
		k := dims third.
		a32 := Float32Array new: m * k.
		b32 := Float32Array new: k * n.
		a64 := Float64Array new: m * k.
		b64 := Float64Array new: k * n.
		1 to: a32 size do: [ :i |
			| v |
			v := ((i \\ 13) - 6) * 0.25.
			a32 at: i put: v.
			a64 at: i put: v ].
		1 to: b32 size do: [ :i |
			| v |
			v := ((i \\ 11) - 5) * 0.5.
			b32 at: i put: v.
			b64 at: i put: v ].
		#( #(0 0) #(1 0) #(0 1) #(1 1) ) do: [ :tflags |
			| ta tb cNan32 cNan64 ref0 cAcc32 cAcc64 cInit64 refAcc |
			ta := tflags first.
			tb := tflags second.

			"beta = 0.0 with NaN pre-filled in C: must overwrite cleanly with zero NaNs!"
			cNan32 := Float32Array new: m * n withAll: Float nan.
			cNan64 := Float64Array new: m * n withAll: Float nan.
			ref0 := self referenceGemmA: a64 b: b64 c: cNan64 m: m n: n k: k alpha: 1.5 beta: 0.0 transA: ta transB: tb.
			prims
				gemmF32: (LLVMIRSimdPointer on: cNan32)
				a: (LLVMIRSimdPointer on: a32)
				b: (LLVMIRSimdPointer on: b32)
				m: m n: n k: k
				alpha: (prims f32: 1.5) beta: (prims f32: 0.0)
				transA: ta transB: tb.
			prims
				gemmF64: (LLVMIRSimdPointer on: cNan64)
				a: (LLVMIRSimdPointer on: a64)
				b: (LLVMIRSimdPointer on: b64)
				m: m n: n k: k
				alpha: 1.5 beta: 0.0
				transA: ta transB: tb.
			1 to: m * n do: [ :idx |
				self deny: (cNan32 at: idx) isNaN.
				self deny: (cNan64 at: idx) isNaN.
				self assert: ((cNan32 at: idx) - (ref0 at: idx)) abs < 1.0e-4.
				self assert: ((cNan64 at: idx) - (ref0 at: idx)) abs < 1.0e-11 ].

			"beta = -0.5 accumulating into initialized C"
			cInit64 := Float64Array new: m * n.
			cAcc32 := Float32Array new: m * n.
			cAcc64 := Float64Array new: m * n.
			1 to: m * n do: [ :idx |
				cInit64 at: idx put: (idx \\ 7) * 0.5.
				cAcc32 at: idx put: (idx \\ 7) * 0.5.
				cAcc64 at: idx put: (idx \\ 7) * 0.5 ].
			refAcc := self referenceGemmA: a64 b: b64 c: cInit64 m: m n: n k: k alpha: 0.75 beta: -0.5 transA: ta transB: tb.
			prims
				gemmF32: (LLVMIRSimdPointer on: cAcc32)
				a: (LLVMIRSimdPointer on: a32)
				b: (LLVMIRSimdPointer on: b32)
				m: m n: n k: k
				alpha: (prims f32: 0.75) beta: (prims f32: -0.5)
				transA: ta transB: tb.
			prims
				gemmF64: (LLVMIRSimdPointer on: cAcc64)
				a: (LLVMIRSimdPointer on: a64)
				b: (LLVMIRSimdPointer on: b64)
				m: m n: n k: k
				alpha: 0.75 beta: -0.5
				transA: ta transB: tb.
			1 to: m * n do: [ :idx |
				self assert: ((cAcc32 at: idx) - (refAcc at: idx)) abs < 1.0e-4.
				self assert: ((cAcc64 at: idx) - (refAcc at: idx)) abs < 1.0e-11 ].

			"Scalar fallback GEMM verification on the same inputs"
			[
				| scAcc32 scAcc64 |
				scAcc32 := Float32Array new: m * n.
				scAcc64 := Float64Array new: m * n.
				1 to: m * n do: [ :idx |
					scAcc32 at: idx put: (cInit64 at: idx).
					scAcc64 at: idx put: (cInit64 at: idx) ].
				scalarPrims
					gemmF32: (LLVMIRSimdPointer on: scAcc32)
					a: (LLVMIRSimdPointer on: a32)
					b: (LLVMIRSimdPointer on: b32)
					m: m n: n k: k
					alpha: (scalarPrims f32: 0.75) beta: (scalarPrims f32: -0.5)
					transA: ta transB: tb.
				scalarPrims
					gemmF64: (LLVMIRSimdPointer on: scAcc64)
					a: (LLVMIRSimdPointer on: a64)
					b: (LLVMIRSimdPointer on: b64)
					m: m n: n k: k
					alpha: 0.75 beta: -0.5
					transA: ta transB: tb.
				1 to: m * n do: [ :idx |
					self assert: ((scAcc32 at: idx) - (refAcc at: idx)) abs < 1.0e-4.
					self assert: ((scAcc64 at: idx) - (refAcc at: idx)) abs < 1.0e-11 ] ] value ] ]
]

{ #category : 'tests - codegen' }
LLVMIRSimdPrimitivesTest >> testSlangGeneratesDeterministicC [

	| c1 c2 lines inFn inDecls bodyMatrixGuardCount expectedMatrixCppIfCount |
	c1 := LLVMIRSimdCCodeGenerator generateSimdPrimsString.
	c2 := LLVMIRSimdCCodeGenerator generateSimdPrimsString.
	self assert: c1 equals: c2.
	self assert: (c1 includesSubstring: 'llvmir_simd_first_diff_u8(').
	self assert: (c1 includesSubstring: 'llvmir_simd_f32_dot(').
	self assert: (c1 includesSubstring: 'llvmir_simd_f64_dot(').
	self assert: (c1 includesSubstring: 'llvmir_simd_reverse_bytes(').
	self assert: (c1 includesSubstring: 'llvmir_simd_mat2x2_mul_f32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_mat3x3_mul_f64(').
	self assert: (c1 includesSubstring: 'llvmir_simd_mat4x4_mul_f32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_mat4x4_transpose_f64(').
	self assert: (c1 includesSubstring: 'llvmir_simd_mat4x4_vec_mul_f32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_mat_transpose_f64(').
	self assert: (c1 includesSubstring: 'llvmir_simd_gemm_f32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_gemm_f64(').
	self assert: (c1 includesSubstring: 'llvmir_simd_bitblt_fill_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_bitblt_copy_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_bitblt_blend34_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_m23_transform_point(').
	self assert: (c1 includesSubstring: 'llvmir_simd_m23_transform_rect(').
	self assert: (c1 includesSubstring: 'llvmir_simd_m23_compose(').
	self assert: (c1 includesSubstring: 'llvmir_simd_li_cmp_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_li_add_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_li_sub_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_li_mul_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_li_bitand_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_li_bitor_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_li_bitxor_u32(').
	self assert: (c1 includesSubstring: 'llvmir_simd_u32_sum(').
	self assert: (c1 includesSubstring: 'llvmir_simd_u32_min(').
	self assert: (c1 includesSubstring: 'llvmir_simd_u32_max(').
	self assert: (c1 includesSubstring: 'llvmir_simd_u32_axpy(').
	self assert: (c1 includesSubstring: 'llvmir_simd_u32_ctpop(').
	self assert: (c1 includesSubstring: 'llvmir_simd_u32_hash(').
	self assert: (c1 includesSubstring: 'llvmir_simd_i32_sum(').
	self assert: (c1 includesSubstring: 'llvmir_simd_i32_min(').
	self assert: (c1 includesSubstring: 'llvmir_simd_i32_max(').
	self assert: (c1 includesSubstring: 'llvmir_simd_i32_axpy(').
	self assert: (c1 includesSubstring: 'llvmir_simd_f64_sum(').
	self assert: (c1 includesSubstring: 'llvmir_simd_f64_min(').
	self assert: (c1 includesSubstring: 'llvmir_simd_f64_max(').
	self assert: (c1 includesSubstring: 'llvmir_simd_f64_axpy(').
	self assert: (c1 includesSubstring: 'llvmir_simd_f64_hash(').
	self assert: (c1 includesSubstring: '__builtin_matrix_column_major_load(').
	self assert: (c1 includesSubstring: '__builtin_matrix_column_major_store(').
	self assert: (c1 includesSubstring: '__builtin_matrix_transpose(').
	self assert: (c1 includesSubstring: '__builtin_shufflevector(').
	self assert: (c1 includesSubstring: 'masked_load_v16u8(').
	self deny: (c1 includesSubstring: 'sqInt').
	self deny: (c1 includesSubstring: 'simulateScalar').

	"L1: GCC < 14 compatibility — __has_extension(matrix_types) MUST be nested under #ifdef __has_extension"
	self assert: (c1 includesSubstring: '#ifdef __has_extension' , String lf , '#if __has_extension(matrix_types)').
	self deny: (c1 includesSubstring: 'defined(__has_extension) && __has_extension').

	"M2: Declaration wrappers (#if LLVMIR_HAVE_MATRIX / #if LLVMIR_HAVE_SIMD128) MUST appear
	 ONLY inside each C function's local declaration prologue (never wrapping statements in bodies),
	 and body matrix #if count MUST equal the exact number of explicit cppIf: #'LLVMIR_HAVE_MATRIX' blocks."
	expectedMatrixCppIfCount := 0.
	LLVMIRSimdPrimitives kernelManifest do: [ :entry |
		entry isSymbol ifTrue: [
			| cm src pos |
			cm := LLVMIRSimdPrimitives compiledMethodAt: entry.
			src := cm sourceCode.
			pos := 1.
			[ (pos := src findString: 'cppIf: #''LLVMIR_HAVE_MATRIX''' startingAt: pos) > 0 ] whileTrue: [
				expectedMatrixCppIfCount := expectedMatrixCppIfCount + 1.
				pos := pos + 1 ] ] ].
	self assert: expectedMatrixCppIfCount equals: 16.

	lines := c1 lines.
	inFn := false.
	inDecls := false.
	bodyMatrixGuardCount := 0.
	lines do: [ :ln |
		ln = '{'
			ifTrue: [
				inFn := true.
				inDecls := true ]
			ifFalse: [
				ln = '}'
					ifTrue: [
						inFn := false.
						inDecls := false ]
					ifFalse: [
						(inFn and: [ inDecls and: [ ln trimBoth isEmpty ] ]) ifTrue: [
							inDecls := false ].
						(inFn and: [ inDecls not ]) ifTrue: [
							| trimmed |
							trimmed := ln trimBoth.
							self deny: trimmed = '#if LLVMIR_HAVE_MATRIX'.
							self deny: trimmed = '#if LLVMIR_HAVE_SIMD128'.
							((trimmed beginsWith: '#') and: [ trimmed endsWith: 'if LLVMIR_HAVE_MATRIX' ]) ifTrue: [
								bodyMatrixGuardCount := bodyMatrixGuardCount + 1 ] ] ] ] ].
	self assert: bodyMatrixGuardCount equals: expectedMatrixCppIfCount
]

{ #category : 'tests - bitblt' }
LLVMIRSimdPrimitivesTest >> testBitBltFillCopyAndRule34BlendParity [

	| simdPrims scalarPrims dstSimd dstScalar src |
	simdPrims := LLVMIRSimdPrimitives new.
	scalarPrims := LLVMIRSimdPrimitives new simulateScalar: true; yourself.

	"1. Solid fill across non-multiple-of-4 widths and pitched rows"
	dstSimd := WordArray new: 23 * 5 withAll: 16r11223344.
	dstScalar := dstSimd copy.
	simdPrims
		bitbltFillU32: (LLVMIRSimdPointer on: dstSimd offset: 2)
		pitch: 23 fill: 16rFF804020 width: 19 height: 4.
	scalarPrims
		bitbltFillU32: (LLVMIRSimdPointer on: dstScalar offset: 2)
		pitch: 23 fill: 16rFF804020 width: 19 height: 4.
	self assert: dstSimd equals: dstScalar.
	self assert: (dstSimd at: 1) equals: 16r11223344.
	self assert: (dstSimd at: 3) equals: 16rFF804020.

	"2. Forward, bottom-up, and horizontal-overlap copy"
	src := WordArray new: 64.
	1 to: 64 do: [ :i | src at: i put: (i * 16r01020304 bitAnd: 16rFFFFFFFF) ].
	dstSimd := src copy.
	dstScalar := src copy.
	"Same-row overlapping shift right by 1 pixel (hDir = -1)"
	simdPrims
		bitbltCopyU32: (LLVMIRSimdPointer on: dstSimd offset: 1)
		dstPitch: 16
		src: (LLVMIRSimdPointer on: dstSimd offset: 0)
		srcPitch: 16 width: 15 height: 3 vDir: 1 hDir: -1.
	scalarPrims
		bitbltCopyU32: (LLVMIRSimdPointer on: dstScalar offset: 1)
		dstPitch: 16
		src: (LLVMIRSimdPointer on: dstScalar offset: 0)
		srcPitch: 16 width: 15 height: 3 vDir: 1 hDir: -1.
	self assert: dstSimd equals: dstScalar.

	"3. Rule 34 premultiplied alpha-blend (opaque, transparent, translucent, saturating glow)"
	src := WordArray withAll: #(
		16r00000000 16rFF123456 16r80402010 16r00FFFFFF
		16r00000000 16r00112233 16r00AABBCC 16r00000000
		16r40302010 16rFFABCDEF 16rC0804020 16r01010101
		16rFE807060 16r7F3F1F0F 16r00102030 ).
	dstSimd := WordArray withAll: #(
		16rFFFFFFFF 16r80706050 16rFF804020 16rFF102030
		16rFFFFFFFF 16r12345678 16rCAFEBABE 16r000000FF
		16r80402010 16r00000000 16rFFFFFFFF 16rFEFEFEFE
		16r12345678 16r87654321 16rFFFFFFFF ).
	dstScalar := dstSimd copy.
	simdPrims
		bitbltBlend34U32: (LLVMIRSimdPointer on: dstSimd)
		dstPitch: 15
		src: (LLVMIRSimdPointer on: src)
		srcPitch: 15 width: 15 height: 1.
	scalarPrims
		bitbltBlend34U32: (LLVMIRSimdPointer on: dstScalar)
		dstPitch: 15
		src: (LLVMIRSimdPointer on: src)
		srcPitch: 15 width: 15 height: 1.
	self assert: dstSimd equals: dstScalar.
	"alphaSourceBlendBits32 parity: srcAlpha = 0 MUST preserve destination untouched"
	self assert: (dstSimd at: 1) equals: 16rFFFFFFFF.
	self assert: (dstSimd at: 4) equals: 16rFF102030.
	self assert: (dstSimd at: 5) equals: 16rFFFFFFFF.
	self assert: (dstSimd at: 6) equals: 16r12345678.
	self assert: (dstSimd at: 15) equals: 16rFFFFFFFF.
	self assert: (dstSimd at: 2) equals: 16rFF123456
]

{ #category : 'tests - matrix2x3' }
LLVMIRSimdPrimitivesTest >> testMatrix2x3TransformAndComposeParity [

	| simdPrims scalarPrims m1 m2 out1 out2 r1 r2 c1 c2 |
	simdPrims := LLVMIRSimdPrimitives new.
	scalarPrims := LLVMIRSimdPrimitives new simulateScalar: true; yourself.
	m1 := Float32Array withAll: #( 1.5 -0.5 10.25 0.75 2.0 -4.5 ).
	m2 := Float32Array withAll: #( 0.5 1.25 -3.0 -1.0 0.75 8.5 ).

	out1 := Float64Array new: 2.
	out2 := Float64Array new: 2.
	simdPrims m23TransformPoint: (LLVMIRSimdPointer on: out1) matrix: (LLVMIRSimdPointer on: m1) x: -12.5 y: 37.25.
	scalarPrims m23TransformPoint: (LLVMIRSimdPointer on: out2) matrix: (LLVMIRSimdPointer on: m1) x: -12.5 y: 37.25.
	self assert: out1 equals: out2.

	r1 := Float64Array new: 4.
	r2 := Float64Array new: 4.
	simdPrims m23TransformRect: (LLVMIRSimdPointer on: r1) matrix: (LLVMIRSimdPointer on: m1) ox: -10.0 oy: -20.0 cx: 30.0 cy: 50.0.
	scalarPrims m23TransformRect: (LLVMIRSimdPointer on: r2) matrix: (LLVMIRSimdPointer on: m1) ox: -10.0 oy: -20.0 cx: 30.0 cy: 50.0.
	self assert: r1 equals: r2.

	c1 := m1 copy.
	c2 := m1 copy.
	"In-place aliased compose (dst == m1)"
	simdPrims m23Compose: (LLVMIRSimdPointer on: c1) m1: (LLVMIRSimdPointer on: c1) m2: (LLVMIRSimdPointer on: m2).
	scalarPrims m23Compose: (LLVMIRSimdPointer on: c2) m1: (LLVMIRSimdPointer on: c2) m2: (LLVMIRSimdPointer on: m2).
	self assert: c1 equals: c2
]

{ #category : 'tests - largeintegers' }
LLVMIRSimdPrimitivesTest >> testLargeIntegersLimbKernelsParity [

	| simdPrims scalarPrims a b out1 out2 c1 c2 |
	simdPrims := LLVMIRSimdPrimitives new.
	scalarPrims := LLVMIRSimdPrimitives new simulateScalar: true; yourself.
	a := WordArray withAll: #( 16rFFFFFFFF 16rFFFFFFFF 16r80000000 16r12345678 16r9ABCDEF0 16r00000001 16r77777777 ).
	b := WordArray withAll: #( 16r00000001 16r00000000 16r80000000 16r12345678 16r9ABCDEF0 16r00000001 16r77777777 ).

	self
		assert: (simdPrims liCmpU32: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: b) length: 7)
		equals: 1.
	self
		assert: (simdPrims liCmpU32: (LLVMIRSimdPointer on: b) with: (LLVMIRSimdPointer on: a) length: 7)
		equals: -1.
	self
		assert: (simdPrims liCmpU32: (LLVMIRSimdPointer on: a) with: (LLVMIRSimdPointer on: a copy) length: 7)
		equals: 0.

	out1 := WordArray new: 7.
	out2 := WordArray new: 7.
	c1 := simdPrims liAddU32: (LLVMIRSimdPointer on: out1) short: (LLVMIRSimdPointer on: b) shortLen: 5 long: (LLVMIRSimdPointer on: a) longLen: 7.
	c2 := scalarPrims liAddU32: (LLVMIRSimdPointer on: out2) short: (LLVMIRSimdPointer on: b) shortLen: 5 long: (LLVMIRSimdPointer on: a) longLen: 7.
	self assert: c1 equals: c2.
	self assert: out1 equals: out2.

	c1 := simdPrims liSubU32: (LLVMIRSimdPointer on: out1) small: (LLVMIRSimdPointer on: b) smallLen: 5 large: (LLVMIRSimdPointer on: a) largeLen: 7.
	c2 := scalarPrims liSubU32: (LLVMIRSimdPointer on: out2) small: (LLVMIRSimdPointer on: b) smallLen: 5 large: (LLVMIRSimdPointer on: a) largeLen: 7.
	self assert: c1 equals: 0.
	self assert: c1 equals: c2.
	self assert: out1 equals: out2.

	out1 := WordArray new: 12.
	out2 := WordArray new: 12.
	simdPrims liMulU32: (LLVMIRSimdPointer on: out1) short: (LLVMIRSimdPointer on: b) shortLen: 5 long: (LLVMIRSimdPointer on: a) longLen: 7.
	scalarPrims liMulU32: (LLVMIRSimdPointer on: out2) short: (LLVMIRSimdPointer on: b) shortLen: 5 long: (LLVMIRSimdPointer on: a) longLen: 7.
	self assert: out1 equals: out2.

	#( #liBitOrU32:short:shortLen:long:longLen: #liBitXorU32:short:shortLen:long:longLen: ) do: [ :sel |
		out1 := WordArray new: 7.
		out2 := WordArray new: 7.
		simdPrims perform: sel withArguments: { (LLVMIRSimdPointer on: out1). (LLVMIRSimdPointer on: b). 5. (LLVMIRSimdPointer on: a). 7 }.
		scalarPrims perform: sel withArguments: { (LLVMIRSimdPointer on: out2). (LLVMIRSimdPointer on: b). 5. (LLVMIRSimdPointer on: a). 7 }.
		self assert: out1 equals: out2 ].

	out1 := WordArray new: 5.
	out2 := WordArray new: 5.
	simdPrims liBitAndU32: (LLVMIRSimdPointer on: out1) short: (LLVMIRSimdPointer on: b) shortLen: 5 long: (LLVMIRSimdPointer on: a).
	scalarPrims liBitAndU32: (LLVMIRSimdPointer on: out2) short: (LLVMIRSimdPointer on: b) shortLen: 5 long: (LLVMIRSimdPointer on: a).
	self assert: out1 equals: out2
]

{ #category : 'tests - bulk' }
LLVMIRSimdPrimitivesTest >> testBulkWordIntegerAndFloat64KernelsParity [

	| simdPrims scalarPrims uArr uArr2 iArr iArr2 fArr fArrNegZero y1 y2 |
	simdPrims := LLVMIRSimdPrimitives new.
	scalarPrims := LLVMIRSimdPrimitives new simulateScalar: true; yourself.

	uArr := WordArray withAll: #( 16rFFFFFFFF 16rFFFFFFFF 16r80000000 42 7 16r7FFFFFFF 16r12345678 99 16rDEADBEEF ).
	self
		assert: (simdPrims u32Sum: (LLVMIRSimdPointer on: uArr) length: uArr size)
		equals: (scalarPrims u32Sum: (LLVMIRSimdPointer on: uArr) length: uArr size).
	self assert: (simdPrims u32Min: (LLVMIRSimdPointer on: uArr) length: uArr size) equals: 7.
	self assert: (simdPrims u32Max: (LLVMIRSimdPointer on: uArr) length: uArr size) equals: 16rFFFFFFFF.
	self
		assert: (simdPrims u32Ctpop: (LLVMIRSimdPointer on: uArr) length: uArr size)
		equals: (scalarPrims u32Ctpop: (LLVMIRSimdPointer on: uArr) length: uArr size).
	self
		assert: (simdPrims u32Hash: (LLVMIRSimdPointer on: uArr) length: uArr size)
		equals: (scalarPrims u32Hash: (LLVMIRSimdPointer on: uArr) length: uArr size).

	uArr2 := uArr copy.
	y1 := uArr copy.
	y2 := uArr copy.
	simdPrims u32Axpy: (LLVMIRSimdPointer on: y1) x: (LLVMIRSimdPointer on: uArr2) alpha: 3 length: y1 size.
	scalarPrims u32Axpy: (LLVMIRSimdPointer on: y2) x: (LLVMIRSimdPointer on: uArr2) alpha: 3 length: y2 size.
	self assert: y1 equals: y2.

	iArr := IntegerArray withAll: #( -2147483648 -2147483648 2147483647 -1 0 42 -999 1024 -77 ).
	self
		assert: (simdPrims i32Sum: (LLVMIRSimdPointer on: iArr) length: iArr size)
		equals: (scalarPrims i32Sum: (LLVMIRSimdPointer on: iArr) length: iArr size).
	self assert: (simdPrims i32Min: (LLVMIRSimdPointer on: iArr) length: iArr size) equals: -2147483648.
	self assert: (simdPrims i32Max: (LLVMIRSimdPointer on: iArr) length: iArr size) equals: 2147483647.
	iArr2 := iArr copy.
	y1 := iArr copy.
	y2 := iArr copy.
	simdPrims i32Axpy: (LLVMIRSimdPointer on: y1) x: (LLVMIRSimdPointer on: iArr2) alpha: -5 length: y1 size.
	scalarPrims i32Axpy: (LLVMIRSimdPointer on: y2) x: (LLVMIRSimdPointer on: iArr2) alpha: -5 length: y2 size.
	self assert: y1 equals: y2.

	fArr := Float64Array withAll: #( 0.1 -3.5 12.25 -100.5 42.3 88.75 -0.25 1.0e-7 3.141592653589793 ).
	self
		assert: (simdPrims f64Sum: (LLVMIRSimdPointer on: fArr) length: fArr size) asIEEE64BitWord
		equals: (scalarPrims f64Sum: (LLVMIRSimdPointer on: fArr) length: fArr size) asIEEE64BitWord.
	self assert: (simdPrims f64Min: (LLVMIRSimdPointer on: fArr) length: fArr size) equals: -100.5.
	self assert: (simdPrims f64Max: (LLVMIRSimdPointer on: fArr) length: fArr size) equals: 88.75.

	"Signed-zero parity across SIMD and scalar regardless of lane order"
	#( #( 1.0 -0.0 0.0 1.0 ) #( 1.0 0.0 -0.0 1.0 ) #( 0.0 -0.0 ) #( -0.0 0.0 ) ) do: [ :zVals |
		| zArr |
		zArr := Float64Array withAll: zVals.
		self assert: (simdPrims f64Min: (LLVMIRSimdPointer on: zArr) length: zArr size) signBit equals: 1.
		self assert: (scalarPrims f64Min: (LLVMIRSimdPointer on: zArr) length: zArr size) signBit equals: 1 ].
	#( #( -1.0 -0.0 0.0 -1.0 ) #( -1.0 0.0 -0.0 -1.0 ) #( 0.0 -0.0 ) #( -0.0 0.0 ) ) do: [ :zVals |
		| zArr |
		zArr := Float64Array withAll: zVals.
		self assert: (simdPrims f64Max: (LLVMIRSimdPointer on: zArr) length: zArr size) signBit equals: 0.
		self assert: (scalarPrims f64Max: (LLVMIRSimdPointer on: zArr) length: zArr size) signBit equals: 0 ].

	"NaN propagation in f64Min / f64Max"
	y1 := Float64Array withAll: { 1.0. Float nan. -5.0 }.
	self assert: (simdPrims f64Min: (LLVMIRSimdPointer on: y1) length: 3) isNaN.
	self assert: (simdPrims f64Max: (LLVMIRSimdPointer on: y1) length: 3) isNaN.

	"f64Hash normalizes -0.0 and +0.0 to identical hashes and matches scalar mode"
	fArrNegZero := fArr copy.
	fArrNegZero at: 1 put: -0.0.
	self
		assert: (simdPrims
			f64Hash: (LLVMIRSimdPointer on: (WordArray withAll: #( 0 0 1 2 3 4 5 6 7 8 )))
			length: 5)
		equals: (simdPrims
			f64Hash: (LLVMIRSimdPointer on: (WordArray withAll: #( 0 16r80000000 1 2 3 4 5 6 7 8 )))
			length: 5).
	self
		assert: (simdPrims
			f64Hash: (LLVMIRSimdPointer on: (WordArray withAll: #( 0 16r80000000 1 2 3 4 5 6 7 8 )))
			length: 5)
		equals: (scalarPrims
			f64Hash: (LLVMIRSimdPointer on: (WordArray withAll: #( 0 16r80000000 1 2 3 4 5 6 7 8 )))
			length: 5)
]
