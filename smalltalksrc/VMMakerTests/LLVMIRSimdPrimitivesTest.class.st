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
