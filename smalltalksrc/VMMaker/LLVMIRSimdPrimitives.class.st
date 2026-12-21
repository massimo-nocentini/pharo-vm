"
Single-source portable SIMD primitive kernels for Pharo's Unified LLVM IR
Instruction Representation (Option 3 — Slang Authoring Frontend).

Every kernel in this class is real, executable Smalltalk:
  1. Translated by LLVMIRSimdCCodeGenerator (Slang/CAST) into
     src/llvmir/src/simd_prims.c, then compiled once at VM build time into
     target-specific vector LLVM IR & machine code:
       - Native x86-64: baseline SSE2 (pcmpeqb, pmovmskb, addps, mulps, addpd, paddd, cmpeqps)
       - Native AArch64: baseline NEON (cmeq.16b, umaxv, fadd.4s, fmul.4s, fadd.2d)
       - WebAssembly: Wasm SIMD128 (v128.load, i8x16.eq, i8x16.shuffle, v128.any_true, f32x4.*, f64x2.*)
  2. Executed directly in Pharo via LLVMIRSimdPointer & LLVMIRSimdVector for
     SUnit testing without compiling C.

Declarative pragmas:
  - <llvmirSimdKernel: 'c_symbol_name'>: exported leaf C kernel
  - <llvmirSimdStatic: 'c_helper_name'>: file-local static helper
  - <simd: #v16u8|#v4f32|#v2f64>: portable 128-bit vector lane specification
  - <llvmIntrinsic: #shufflevector|#maskedTail|#reduceOr>: portable vector intrinsic usage

Rules:
  - Pure leaf functions: NO VM headers, NO globals, NO allocations, NO setjmp/longjmp.
  - Zero over-reads past [ptr, ptr + n): every vector loop stops at i + VEC <= n
    and finishes with an exact scalar or masked tail.
  - Strict IEEE-754 semantics (-ffp-contract=off, no fast-math).
"
Class {
	#name : 'LLVMIRSimdPrimitives',
	#superclass : 'SlangClass',
	#instVars : [
		'simulateScalar'
	],
	#category : 'VMMaker-LLVMIR',
	#package : 'VMMaker',
	#tag : 'LLVMIR'
}

{ #category : 'translation' }
LLVMIRSimdPrimitives class >> kernelManifest [
	"Ordered manifest of section banners (Strings) and generated selectors (Symbols).
	 Preserves exact deterministic function order in src/llvmir/src/simd_prims.c."

	^ #(
		'1. First differing byte index (prim 158, MiscPrimitivePlugin>>compareString)'
		#firstDiffU8:with:length:

		'2. ByteString compare with optional 256-byte collation table (prim 158)'
		#compareBytesCollated:len1:with:len2:order:

		'3. Byte-array exact equality (prim 156: ByteArray>>=)'
		#bytesEqual:with:length:

		'4. Index of ASCII/byte value in byte buffer (MiscPrimitivePlugin)'
		#indexOfByte:start:length:needle:

		'5. Find first byte in 256-byte inclusion map (MiscPrimitivePlugin)'
		#findFirstInSet:start:length:map:

		'6. Substring search with 256-byte matchTable (MiscPrimitivePlugin)'
		#findSubstring:keyLen:in:bodyLen:start:table:

		'7. Forward byte copy (prim 105: replaceFrom:to:with:startingAt: bits fast path)'
		#copyBytesFwd:from:length:

		'8. Float32Array element-wise array ops (FloatArrayPlugin)'
		#f32AddDisjoint:with:length:
		#f32AddSelf:length:
		#f32AddArray:with:length:
		#f32SubDisjoint:with:length:
		#f32SubSelf:length:
		#f32SubArray:with:length:
		#f32MulDisjoint:with:length:
		#f32MulSelf:length:
		#f32MulArray:with:length:
		#f32DivDisjoint:with:length:
		#f32DivSelf:length:
		#f32DivArray:with:length:

		'9. Float32Array zero pre-scan (FloatArrayPlugin>>primitiveDivFloatArray)'
		#f32HasZero:length:

		'10. Float32Array scalar ops (strict double arithmetic matching FloatArrayPlugin)'
		#f32AddScalar:value:length:
		#f32SubScalar:value:length:
		#f32MulScalar:value:length:

		'11. Float32Array exact IEEE-754 equality (FloatArrayPlugin>>primitiveEqual)'
		#f32Equal:with:length:

		'12. Float32Array hash (FloatArrayPlugin>>primitiveHashArray)'
		#f32Hash:length:

		'13. Portable shufflevector & masked-tail kernels (v16u8, v4f32, v2f64)'
		#reverseBytes:from:length:
		#maskedCopyTailU8:from:length:
		#f32Dot:with:length:
		#f64AddDisjoint:with:length:
		#f64AddSelf:length:
		#f64AddArray:with:length:
		#f64Dot:with:length:

		'14. Portable @llvm.matrix.* column-major matrix & GEMM kernels (MatrixVM)'
		#mat2x2MulF32:with:with:
		#mat2x2MulF64:with:with:
		#mat3x3MulF32:with:with:
		#mat3x3MulF64:with:with:
		#mat4x4MulF32:with:with:
		#mat4x4MulF64:with:with:
		#mat4x4TransposeF32:from:
		#mat4x4TransposeF64:from:
		#mat4x4VecMulF32:matrix:vector:
		#mat4x4VecMulF64:matrix:vector:
		#matTransposeF32:from:rows:cols:
		#matTransposeF64:from:rows:cols:
		#gemmF32:a:b:m:n:k:alpha:beta:transA:transB:
		#gemmF64:a:b:m:n:k:alpha:beta:transA:transB:
	)
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> anyMaskV16I8: maskVec [
	<doNotGenerate>
	^ maskVec anyMaskNonZero
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> anyMaskV4I32: maskVec [
	<doNotGenerate>
	^ maskVec anyMaskNonZero
]

{ #category : 'kernels - bytes' }
LLVMIRSimdPrimitives >> bytesEqual: a with: b length: n [
	<llvmirSimdKernel: 'llvmir_simd_bytes_equal'>
	<simd: #v16u8>
	<llvmIntrinsic: #reduceOr>
	<returnTypeC: 'int32_t'>
	<var: #a type: 'const uint8_t *'>
	<var: #b type: 'const uint8_t *'>
	<var: #n type: 'int64_t'>
	| i d0 d1 va vb |
	<var: #i type: 'int64_t'>
	<var: #d0 type: 'v16i8'>
	<var: #d1 type: 'v16i8'>
	<var: #va type: 'v16u8'>
	<var: #vb type: 'v16u8'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 32 <= n ] whileTrue: [
			d0 := self vecNeqV16U8: (self loadV16U8: a + i) with: (self loadV16U8: b + i).
			d1 := self vecNeqV16U8: (self loadV16U8: a + i + 16) with: (self loadV16U8: b + i + 16).
			(self unlikely: (self anyMaskV16I8: (self vecBitOrV16I8: d0 with: d1))) ifTrue: [
				^ 0 ].
			i := i + 32 ].
		[ i + 16 <= n ] whileTrue: [
			va := self loadV16U8: a + i.
			vb := self loadV16U8: b + i.
			(self unlikely: (self anyMaskV16I8: (self vecNeqV16U8: va with: vb))) ifTrue: [
				^ 0 ].
			i := i + 16 ] ].
	[ i < n ] whileTrue: [
		(a at: i) ~= (b at: i) ifTrue: [ ^ 0 ].
		i := i + 1 ].
	^ 1
]

{ #category : 'kernels - bytes' }
LLVMIRSimdPrimitives >> compareBytesCollated: s1 len1: len1 with: s2 len2: len2 order: order [
	<llvmirSimdKernel: 'llvmir_simd_compare_bytes_collated'>
	<simd: #v16u8>
	<returnTypeC: 'int64_t'>
	<var: #s1 type: 'const uint8_t *'>
	<var: #len1 type: 'int64_t'>
	<var: #s2 type: 'const uint8_t *'>
	<var: #len2 type: 'int64_t'>
	<var: #order type: 'const uint8_t *'>
	| minLen k pos falseDiffs c1 c2 |
	<var: #minLen type: 'int64_t'>
	<var: #k type: 'int64_t'>
	<var: #pos type: 'int64_t'>
	<var: #falseDiffs type: 'int32_t'>
	<var: #c1 type: 'int64_t'>
	<var: #c2 type: 'int64_t'>
	minLen := len1 < len2 ifTrue: [ len1 ] ifFalse: [ len2 ].
	(self isNullU8Ptr: order) ifTrue: [
		k := self firstDiffU8: s1 with: s2 length: minLen.
		k < minLen ifTrue: [
			^ (self i64: (s1 at: k)) - (self i64: (s2 at: k)) ].
		^ len1 - len2 ].
	pos := 0.
	falseDiffs := 0.
	[ pos < minLen ] whileTrue: [
		k := pos + (self firstDiffU8: s1 + pos with: s2 + pos length: minLen - pos).
		k >= minLen ifTrue: [ ^ len1 - len2 ].
		c1 := self i64: (order at: (s1 at: k)).
		c2 := self i64: (order at: (s2 at: k)).
		c1 ~= c2 ifTrue: [ ^ c1 - c2 ].
		pos := k + 1.
		falseDiffs := falseDiffs + 1.
		falseDiffs >= 4 ifTrue: [
			[ pos < minLen ] whileTrue: [
				c1 := self i64: (order at: (s1 at: pos)).
				c2 := self i64: (order at: (s2 at: pos)).
				c1 ~= c2 ifTrue: [ ^ c1 - c2 ].
				pos := pos + 1 ].
			^ len1 - len2 ] ].
	^ len1 - len2
]

{ #category : 'kernels - bytes' }
LLVMIRSimdPrimitives >> copyBytesFwd: dst from: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_copy_bytes_fwd'>
	<simd: #v16u8>
	<returnTypeC: 'void'>
	<var: #dst type: 'uint8_t *'>
	<var: #src type: 'const uint8_t *'>
	<var: #n type: 'int64_t'>
	| i v |
	<var: #i type: 'int64_t'>
	<var: #v type: 'v16u8'>
	(dst = src or: [ n <= 0 ]) ifTrue: [ ^ self ].
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 16 <= n ] whileTrue: [
			v := self loadV16U8: src + i.
			self storeV16U8: dst + i value: v.
			i := i + 16 ] ].
	[ i < n ] whileTrue: [
		dst at: i put: (src at: i).
		i := i + 1 ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> cppIf: conditionSymbol ifTrue: aBlock [
	<doNotGenerate>
	self simulateScalar ifTrue: [ ^ nil ].
	^ aBlock value
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> simulateScalar [
	<doNotGenerate>
	^ simulateScalar == true
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> simulateScalar: aBoolean [
	<doNotGenerate>
	simulateScalar := aBoolean == true
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> cppIf: conditionSymbol ifTrue: trueBlock ifFalse: falseBlock [
	<doNotGenerate>
	^ conditionSymbol = #'__wasm_simd128__'
		  ifTrue: [ falseBlock value ]
		  ifFalse: [ trueBlock value ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> defined: aSymbol [
	<doNotGenerate>
	^ aSymbol
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> f32: aValue [
	<doNotGenerate>
	| arr |
	arr := Float32Array new: 1.
	arr at: 1 put: aValue asFloat.
	^ arr at: 1
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32AddArray: dst with: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_add_array'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float *'>
	<var: #src type: 'const float *'>
	<var: #n type: 'int64_t'>
	dst = src
		ifTrue: [ self f32AddSelf: dst length: n ]
		ifFalse: [ self f32AddDisjoint: dst with: src length: n ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32AddDisjoint: dst with: src length: n [
	<llvmirSimdStatic: 'f32_add_disjoint'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #src type: 'const float * __restrict'>
	<var: #n type: 'int64_t'>
	| i |
	<var: #i type: 'int64_t'>
	i := 0.
	[ i < n ] whileTrue: [
		dst at: i put: (self f32: (self f64: (dst at: i)) + (self f64: (src at: i))).
		i := i + 1 ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32AddScalar: dst value: val length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_add_scalar'>
	<simd: #v2f64>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #val type: 'double'>
	<var: #n type: 'int64_t'>
	| vf i |
	<var: #vf type: 'float'>
	<var: #i type: 'int64_t'>
	vf := self f32: val.
	(self f64: vf) = val ifTrue: [
		i := 0.
		[ i < n ] whileTrue: [
			dst at: i put: (dst at: i) + vf.
			i := i + 1 ].
		^ self ].
	i := 0.
	[ i < n ] whileTrue: [
		dst at: i put: (self f32: (self f64: (dst at: i)) + val).
		i := i + 1 ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32AddSelf: dst length: n [
	<llvmirSimdStatic: 'f32_add_self'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #n type: 'int64_t'>
	| i x |
	<var: #i type: 'int64_t'>
	<var: #x type: 'double'>
	i := 0.
	[ i < n ] whileTrue: [
		x := self f64: (dst at: i).
		dst at: i put: (self f32: x + x).
		i := i + 1 ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32DivArray: dst with: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_div_array'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float *'>
	<var: #src type: 'const float *'>
	<var: #n type: 'int64_t'>
	dst = src
		ifTrue: [ self f32DivSelf: dst length: n ]
		ifFalse: [ self f32DivDisjoint: dst with: src length: n ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32DivDisjoint: dst with: src length: n [
	<llvmirSimdStatic: 'f32_div_disjoint'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #src type: 'const float * __restrict'>
	<var: #n type: 'int64_t'>
	| i |
	<var: #i type: 'int64_t'>
	i := 0.
	[ i < n ] whileTrue: [
		dst at: i put: (self f32: (self fdiv: (self f64: (dst at: i)) by: (self f64: (src at: i)))).
		i := i + 1 ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32DivSelf: dst length: n [
	<llvmirSimdStatic: 'f32_div_self'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #n type: 'int64_t'>
	| i x |
	<var: #i type: 'int64_t'>
	<var: #x type: 'double'>
	i := 0.
	[ i < n ] whileTrue: [
		x := self f64: (dst at: i).
		dst at: i put: (self f32: (self fdiv: x by: x)).
		i := i + 1 ]
]

{ #category : 'kernels - shufflevector' }
LLVMIRSimdPrimitives >> f32Dot: a with: b length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_dot'>
	<simd: #v4f32>
	<llvmIntrinsic: #shufflevector>
	<llvmIntrinsic: #maskedTail>
	<returnTypeC: 'float'>
	<var: #a type: 'const float *'>
	<var: #b type: 'const float *'>
	<var: #n type: 'int64_t'>
	| i acc sum va vb ta tb s1 s2 rem |
	<var: #i type: 'int64_t'>
	<var: #rem type: 'int64_t'>
	<var: #sum type: 'float'>
	<var: #acc type: 'v4f32'>
	<var: #va type: 'v4f32'>
	<var: #vb type: 'v4f32'>
	<var: #ta type: 'v4f32'>
	<var: #tb type: 'v4f32'>
	<var: #s1 type: 'v4f32'>
	<var: #s2 type: 'v4f32'>
	i := 0.
	sum := self f32: 0.0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		acc := self splatV4F32: (self f32: 0.0).
		[ i + 4 <= n ] whileTrue: [
			va := self loadV4F32: a + i.
			vb := self loadV4F32: b + i.
			acc := self vecAddV4F32: acc with: (self vecMulV4F32: va with: vb).
			i := i + 4 ].
		rem := n - i.
		rem > 0 ifTrue: [
			ta := self maskedLoadV4F32: a + i count: rem.
			tb := self maskedLoadV4F32: b + i count: rem.
			acc := self vecAddV4F32: acc with: (self vecMulV4F32: ta with: tb).
			i := n ].
		s1 := self vecAddV4F32: acc with: (self shuffleV4F32: acc with: acc mask: #(2 3 0 1)).
		s2 := self vecAddV4F32: s1 with: (self shuffleV4F32: s1 with: s1 mask: #(1 0 3 2)).
		^ self extractLaneV4F32: s2 at: 0 ].
	[ i < n ] whileTrue: [
		sum := sum + ((a at: i) * (b at: i)).
		i := i + 1 ].
	^ sum
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32Equal: a with: b length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_equal'>
	<simd: #v4f32>
	<llvmIntrinsic: #reduceOr>
	<returnTypeC: 'int32_t'>
	<var: #a type: 'const float *'>
	<var: #b type: 'const float *'>
	<var: #n type: 'int64_t'>
	| i d0 d1 va vb neqOrNan |
	<var: #i type: 'int64_t'>
	<var: #d0 type: 'v4i32'>
	<var: #d1 type: 'v4i32'>
	<var: #va type: 'v4f32'>
	<var: #vb type: 'v4f32'>
	<var: #neqOrNan type: 'v4i32'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 8 <= n ] whileTrue: [
			d0 := self vecBitNotV4I32: (self vecEqV4F32: (self loadV4F32: a + i) with: (self loadV4F32: b + i)).
			d1 := self vecBitNotV4I32: (self vecEqV4F32: (self loadV4F32: a + i + 4) with: (self loadV4F32: b + i + 4)).
			(self unlikely: (self anyMaskV4I32: (self vecBitOrV4I32: d0 with: d1))) ifTrue: [
				^ 0 ].
			i := i + 8 ].
		[ i + 4 <= n ] whileTrue: [
			va := self loadV4F32: a + i.
			vb := self loadV4F32: b + i.
			neqOrNan := self vecBitNotV4I32: (self vecEqV4F32: va with: vb).
			(self unlikely: (self anyMaskV4I32: neqOrNan)) ifTrue: [
				^ 0 ].
			i := i + 4 ] ].
	[ i < n ] whileTrue: [
		((a at: i) = (b at: i)) ifFalse: [ ^ 0 ].
		i := i + 1 ].
	^ 1
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32HasZero: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_has_zero'>
	<simd: #v4f32>
	<llvmIntrinsic: #reduceOr>
	<returnTypeC: 'int32_t'>
	<var: #src type: 'const float *'>
	<var: #n type: 'int64_t'>
	| i vz v |
	<var: #i type: 'int64_t'>
	<var: #vz type: 'v4f32'>
	<var: #v type: 'v4f32'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		vz := self splatV4F32: (self f32: 0.0).
		[ i + 4 <= n ] whileTrue: [
			v := self loadV4F32: src + i.
			(self unlikely: (self anyMaskV4I32: (self vecEqV4F32: v with: vz))) ifTrue: [
				^ 1 ].
			i := i + 4 ] ].
	[ i < n ] whileTrue: [
		(src at: i) = (self f32: 0.0) ifTrue: [ ^ 1 ].
		i := i + 1 ].
	^ 0
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32Hash: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_hash'>
	<simd: #v4f32>
	<returnTypeC: 'uint32_t'>
	<var: #a type: 'const uint32_t * __restrict'>
	<var: #n type: 'int64_t'>
	| sum i |
	<var: #sum type: 'uint32_t'>
	<var: #i type: 'int64_t'>
	sum := self u32Const: 0.
	i := 0.
	[ i < n ] whileTrue: [
		sum := (sum + (a at: i)) bitAnd: (self u32Const: 16rFFFFFFFF).
		i := i + 1 ].
	^ sum bitAnd: (self u32Const: 16r1FFFFFFF)
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32MulArray: dst with: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_mul_array'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float *'>
	<var: #src type: 'const float *'>
	<var: #n type: 'int64_t'>
	dst = src
		ifTrue: [ self f32MulSelf: dst length: n ]
		ifFalse: [ self f32MulDisjoint: dst with: src length: n ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32MulDisjoint: dst with: src length: n [
	<llvmirSimdStatic: 'f32_mul_disjoint'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #src type: 'const float * __restrict'>
	<var: #n type: 'int64_t'>
	| i |
	<var: #i type: 'int64_t'>
	i := 0.
	[ i < n ] whileTrue: [
		dst at: i put: (self f32: (self f64: (dst at: i)) * (self f64: (src at: i))).
		i := i + 1 ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32MulScalar: dst value: val length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_mul_scalar'>
	<simd: #v2f64>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #val type: 'double'>
	<var: #n type: 'int64_t'>
	| vf i |
	<var: #vf type: 'float'>
	<var: #i type: 'int64_t'>
	vf := self f32: val.
	(self f64: vf) = val ifTrue: [
		i := 0.
		[ i < n ] whileTrue: [
			dst at: i put: (dst at: i) * vf.
			i := i + 1 ].
		^ self ].
	i := 0.
	[ i < n ] whileTrue: [
		dst at: i put: (self f32: (self f64: (dst at: i)) * val).
		i := i + 1 ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32MulSelf: dst length: n [
	<llvmirSimdStatic: 'f32_mul_self'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #n type: 'int64_t'>
	| i x |
	<var: #i type: 'int64_t'>
	<var: #x type: 'double'>
	i := 0.
	[ i < n ] whileTrue: [
		x := self f64: (dst at: i).
		dst at: i put: (self f32: x * x).
		i := i + 1 ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32SubArray: dst with: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_sub_array'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float *'>
	<var: #src type: 'const float *'>
	<var: #n type: 'int64_t'>
	dst = src
		ifTrue: [ self f32SubSelf: dst length: n ]
		ifFalse: [ self f32SubDisjoint: dst with: src length: n ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32SubDisjoint: dst with: src length: n [
	<llvmirSimdStatic: 'f32_sub_disjoint'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #src type: 'const float * __restrict'>
	<var: #n type: 'int64_t'>
	| i |
	<var: #i type: 'int64_t'>
	i := 0.
	[ i < n ] whileTrue: [
		dst at: i put: (self f32: (self f64: (dst at: i)) - (self f64: (src at: i))).
		i := i + 1 ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32SubScalar: dst value: val length: n [
	<llvmirSimdKernel: 'llvmir_simd_f32_sub_scalar'>
	<simd: #v2f64>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #val type: 'double'>
	<var: #n type: 'int64_t'>
	| vf i |
	<var: #vf type: 'float'>
	<var: #i type: 'int64_t'>
	vf := self f32: val.
	(self f64: vf) = val ifTrue: [
		i := 0.
		[ i < n ] whileTrue: [
			dst at: i put: (dst at: i) - vf.
			i := i + 1 ].
		^ self ].
	i := 0.
	[ i < n ] whileTrue: [
		dst at: i put: (self f32: (self f64: (dst at: i)) - val).
		i := i + 1 ]
]

{ #category : 'kernels - float32' }
LLVMIRSimdPrimitives >> f32SubSelf: dst length: n [
	<llvmirSimdStatic: 'f32_sub_self'>
	<simd: #v4f32>
	<returnTypeC: 'void'>
	<var: #dst type: 'float * __restrict'>
	<var: #n type: 'int64_t'>
	| i x |
	<var: #i type: 'int64_t'>
	<var: #x type: 'double'>
	i := 0.
	[ i < n ] whileTrue: [
		x := self f64: (dst at: i).
		dst at: i put: (self f32: x - x).
		i := i + 1 ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> f64: aValue [
	<doNotGenerate>
	^ aValue asFloat
]

{ #category : 'kernels - shufflevector' }
LLVMIRSimdPrimitives >> f64AddArray: dst with: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_f64_add_array'>
	<simd: #v2f64>
	<returnTypeC: 'void'>
	<var: #dst type: 'double *'>
	<var: #src type: 'const double *'>
	<var: #n type: 'int64_t'>
	dst = src
		ifTrue: [ self f64AddSelf: dst length: n ]
		ifFalse: [ self f64AddDisjoint: dst with: src length: n ]
]

{ #category : 'kernels - shufflevector' }
LLVMIRSimdPrimitives >> f64AddDisjoint: dst with: src length: n [
	<llvmirSimdStatic: 'f64_add_disjoint'>
	<simd: #v2f64>
	<returnTypeC: 'void'>
	<var: #dst type: 'double * __restrict'>
	<var: #src type: 'const double * __restrict'>
	<var: #n type: 'int64_t'>
	| i |
	<var: #i type: 'int64_t'>
	i := 0.
	[ i < n ] whileTrue: [
		dst at: i put: (dst at: i) + (src at: i).
		i := i + 1 ]
]

{ #category : 'kernels - shufflevector' }
LLVMIRSimdPrimitives >> f64AddSelf: dst length: n [
	<llvmirSimdStatic: 'f64_add_self'>
	<simd: #v2f64>
	<returnTypeC: 'void'>
	<var: #dst type: 'double * __restrict'>
	<var: #n type: 'int64_t'>
	| i x |
	<var: #i type: 'int64_t'>
	<var: #x type: 'double'>
	i := 0.
	[ i < n ] whileTrue: [
		x := dst at: i.
		dst at: i put: x + x.
		i := i + 1 ]
]

{ #category : 'kernels - shufflevector' }
LLVMIRSimdPrimitives >> f64Dot: a with: b length: n [
	<llvmirSimdKernel: 'llvmir_simd_f64_dot'>
	<simd: #v2f64>
	<llvmIntrinsic: #shufflevector>
	<llvmIntrinsic: #maskedTail>
	<returnTypeC: 'double'>
	<var: #a type: 'const double *'>
	<var: #b type: 'const double *'>
	<var: #n type: 'int64_t'>
	| i rem sum acc va vb ta tb s1 |
	<var: #i type: 'int64_t'>
	<var: #rem type: 'int64_t'>
	<var: #sum type: 'double'>
	<var: #acc type: 'v2f64'>
	<var: #va type: 'v2f64'>
	<var: #vb type: 'v2f64'>
	<var: #ta type: 'v2f64'>
	<var: #tb type: 'v2f64'>
	<var: #s1 type: 'v2f64'>
	i := 0.
	sum := 0.0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		acc := self splatV2F64: 0.0.
		[ i + 2 <= n ] whileTrue: [
			va := self loadV2F64: a + i.
			vb := self loadV2F64: b + i.
			acc := self vecAddV2F64: acc with: (self vecMulV2F64: va with: vb).
			i := i + 2 ].
		rem := n - i.
		rem > 0 ifTrue: [
			ta := self maskedLoadV2F64: a + i count: rem.
			tb := self maskedLoadV2F64: b + i count: rem.
			acc := self vecAddV2F64: acc with: (self vecMulV2F64: ta with: tb).
			i := n ].
		s1 := self vecAddV2F64: acc with: (self shuffleV2F64: acc with: acc mask: #(1 0)).
		^ self extractLaneV2F64: s1 at: 0 ].
	[ i < n ] whileTrue: [
		sum := sum + ((a at: i) * (b at: i)).
		i := i + 1 ].
	^ sum
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> fdiv: a by: b [
	<doNotGenerate>
	^ a / b
]

{ #category : 'kernels - bytes' }
LLVMIRSimdPrimitives >> findFirstInSet: s start: start0 length: n map: map256 [
	<llvmirSimdKernel: 'llvmir_simd_find_first_in_set'>
	<simd: #v16u8>
	<llvmIntrinsic: #reduceOr>
	<returnTypeC: 'int64_t'>
	<var: #s type: 'const uint8_t *'>
	<var: #start0 type: 'int64_t'>
	<var: #n type: 'int64_t'>
	<var: #map256 type: 'const uint8_t *'>
	| i targets count base k j vzero mv t0 t1 t2 t3 t4 t5 t6 t7 v hit |
	<var: #i type: 'int64_t'>
	<var: #targets declareC: 'uint8_t targets[8]'>
	<var: #count type: 'int32_t'>
	<var: #base type: 'int32_t'>
	<var: #k type: 'int32_t'>
	<var: #j type: 'int64_t'>
	<var: #vzero type: 'v16u8'>
	<var: #mv type: 'v16u8'>
	<var: #t0 type: 'v16u8'>
	<var: #t1 type: 'v16u8'>
	<var: #t2 type: 'v16u8'>
	<var: #t3 type: 'v16u8'>
	<var: #t4 type: 'v16u8'>
	<var: #t5 type: 'v16u8'>
	<var: #t6 type: 'v16u8'>
	<var: #t7 type: 'v16u8'>
	<var: #v type: 'v16u8'>
	<var: #hit type: 'v16i8'>
	i := start0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		n - start0 >= 32 ifTrue: [
			targets := self simAllocU8: 8.
			count := 0.
			vzero := self splatV16U8: 0.
			base := 0.
			[ base < 256 and: [ count <= 8 ] ] whileTrue: [
				mv := self loadV16U8: map256 + base.
				(self anyMaskV16I8: (self vecNeqV16U8: mv with: vzero)) ifTrue: [
					k := 0.
					[ k < 16 and: [ count <= 8 ] ] whileTrue: [
						(map256 at: base + k) ~= 0 ifTrue: [
							count = 8
								ifTrue: [ count := 9 ]
								ifFalse: [
									targets at: count put: (self u8: base + k).
									count := count + 1 ] ].
						k := k + 1 ] ].
				base := base + 16 ].
			count = 0 ifTrue: [ ^ 0 ].
			count = 1 ifTrue: [
				^ self indexOfByte: s start: start0 length: n needle: (targets at: 0) ].
			count <= 4 ifTrue: [
				t0 := self splatV16U8: (targets at: 0).
				t1 := self splatV16U8: (targets at: 1).
				t2 := self splatV16U8: (targets at: (count > 2 ifTrue: [ 2 ] ifFalse: [ 0 ])).
				t3 := self splatV16U8: (targets at: (count > 3 ifTrue: [ 3 ] ifFalse: [ 0 ])).
				[ i + 16 <= n ] whileTrue: [
					v := self loadV16U8: s + i.
					hit := self
						       vecBitOrV16I8: (self vecBitOrV16I8: (self vecEqV16U8: v with: t0) with: (self vecEqV16U8: v with: t1))
						       with: (self vecBitOrV16I8: (self vecEqV16U8: v with: t2) with: (self vecEqV16U8: v with: t3)).
					(self unlikely: (self anyMaskV16I8: hit)) ifTrue: [
						j := 0.
						[ j < 16 ] whileTrue: [
							(map256 at: (s at: i + j)) ~= 0 ifTrue: [ ^ i + j + 1 ].
							j := j + 1 ] ].
					i := i + 16 ].
				[ i < n ] whileTrue: [
					(map256 at: (s at: i)) ~= 0 ifTrue: [ ^ i + 1 ].
					i := i + 1 ].
				^ 0 ].
			count <= 8 ifTrue: [
				t0 := self splatV16U8: (targets at: 0).
				t1 := self splatV16U8: (targets at: 1).
				t2 := self splatV16U8: (targets at: 2).
				t3 := self splatV16U8: (targets at: 3).
				t4 := self splatV16U8: (targets at: 4).
				t5 := self splatV16U8: (targets at: (count > 5 ifTrue: [ 5 ] ifFalse: [ 0 ])).
				t6 := self splatV16U8: (targets at: (count > 6 ifTrue: [ 6 ] ifFalse: [ 0 ])).
				t7 := self splatV16U8: (targets at: (count > 7 ifTrue: [ 7 ] ifFalse: [ 0 ])).
				[ i + 16 <= n ] whileTrue: [
					v := self loadV16U8: s + i.
					hit := self
						       vecBitOrV16I8: (self
								        vecBitOrV16I8: (self vecBitOrV16I8: (self vecEqV16U8: v with: t0) with: (self vecEqV16U8: v with: t1))
								        with: (self vecBitOrV16I8: (self vecEqV16U8: v with: t2) with: (self vecEqV16U8: v with: t3)))
						       with: (self
								        vecBitOrV16I8: (self vecBitOrV16I8: (self vecEqV16U8: v with: t4) with: (self vecEqV16U8: v with: t5))
								        with: (self vecBitOrV16I8: (self vecEqV16U8: v with: t6) with: (self vecEqV16U8: v with: t7))).
					(self unlikely: (self anyMaskV16I8: hit)) ifTrue: [
						j := 0.
						[ j < 16 ] whileTrue: [
							(map256 at: (s at: i + j)) ~= 0 ifTrue: [ ^ i + j + 1 ].
							j := j + 1 ] ].
					i := i + 16 ].
				[ i < n ] whileTrue: [
					(map256 at: (s at: i)) ~= 0 ifTrue: [ ^ i + 1 ].
					i := i + 1 ].
				^ 0 ] ] ].
	[ i < n ] whileTrue: [
		(map256 at: (s at: i)) ~= 0 ifTrue: [ ^ i + 1 ].
		i := i + 1 ].
	^ 0
]

{ #category : 'kernels - bytes' }
LLVMIRSimdPrimitives >> findSubstring: key keyLen: keyLen in: body bodyLen: bodyLen start: start0 table: table [
	<llvmirSimdKernel: 'llvmir_simd_find_substring'>
	<simd: #v16u8>
	<llvmIntrinsic: #reduceOr>
	<returnTypeC: 'int64_t'>
	<var: #key type: 'const uint8_t *'>
	<var: #keyLen type: 'int64_t'>
	<var: #body type: 'const uint8_t *'>
	<var: #bodyLen type: 'int64_t'>
	<var: #start0 type: 'int64_t'>
	<var: #table type: 'const uint8_t *'>
	| endPos k0Mapped eqBytes eqCount base m c0 pos j idx vk0 tv vc0 vc1 vc2 vc3 bv hit |
	<var: #endPos type: 'int64_t'>
	<var: #k0Mapped type: 'uint8_t'>
	<var: #eqBytes declareC: 'uint8_t eqBytes[4]'>
	<var: #eqCount type: 'int32_t'>
	<var: #base type: 'int32_t'>
	<var: #m type: 'int32_t'>
	<var: #c0 type: 'uint8_t'>
	<var: #pos type: 'int64_t'>
	<var: #j type: 'int64_t'>
	<var: #idx type: 'int64_t'>
	<var: #vk0 type: 'v16u8'>
	<var: #tv type: 'v16u8'>
	<var: #vc0 type: 'v16u8'>
	<var: #vc1 type: 'v16u8'>
	<var: #vc2 type: 'v16u8'>
	<var: #vc3 type: 'v16u8'>
	<var: #bv type: 'v16u8'>
	<var: #hit type: 'v16i8'>
	(keyLen <= 0 or: [ start0 > (bodyLen - keyLen) ]) ifTrue: [ ^ 0 ].
	endPos := bodyLen - keyLen + 1.
	k0Mapped := table at: (key at: 0).
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		endPos - start0 >= 16 ifTrue: [
			eqBytes := self simAllocU8: 4.
			eqCount := 0.
			vk0 := self splatV16U8: k0Mapped.
			base := 0.
			[ base < 256 and: [ eqCount <= 4 ] ] whileTrue: [
				tv := self loadV16U8: table + base.
				(self anyMaskV16I8: (self vecEqV16U8: tv with: vk0)) ifTrue: [
					m := 0.
					[ m < 16 and: [ eqCount <= 4 ] ] whileTrue: [
						(table at: base + m) = k0Mapped ifTrue: [
							eqCount = 4
								ifTrue: [ eqCount := 5 ]
								ifFalse: [
									eqBytes at: eqCount put: (self u8: base + m).
									eqCount := eqCount + 1 ] ].
						m := m + 1 ] ].
				base := base + 16 ].
			eqCount = 1 ifTrue: [
				c0 := eqBytes at: 0.
				vc0 := self splatV16U8: c0.
				pos := start0.
				[ pos + 16 <= endPos ] whileTrue: [
					bv := self loadV16U8: body + pos.
					(self unlikely: (self anyMaskV16I8: (self vecEqV16U8: bv with: vc0))) ifTrue: [
						j := 0.
						[ j < 16 ] whileTrue: [
							(body at: pos + j) = c0 ifTrue: [
								idx := 1.
								[ idx < keyLen and: [ (table at: (body at: pos + j + idx)) = (table at: (key at: idx)) ] ]
									whileTrue: [ idx := idx + 1 ].
								idx = keyLen ifTrue: [ ^ pos + j + 1 ] ].
							j := j + 1 ] ].
					pos := pos + 16 ].
				[ pos < endPos ] whileTrue: [
					(body at: pos) = c0 ifTrue: [
						idx := 1.
						[ idx < keyLen and: [ (table at: (body at: pos + idx)) = (table at: (key at: idx)) ] ]
							whileTrue: [ idx := idx + 1 ].
						idx = keyLen ifTrue: [ ^ pos + 1 ] ].
					pos := pos + 1 ].
				^ 0 ].
			eqCount <= 4 ifTrue: [
				vc0 := self splatV16U8: (eqBytes at: 0).
				vc1 := self splatV16U8: (eqBytes at: 1).
				vc2 := self splatV16U8: (eqBytes at: (eqCount > 2 ifTrue: [ 2 ] ifFalse: [ 0 ])).
				vc3 := self splatV16U8: (eqBytes at: (eqCount > 3 ifTrue: [ 3 ] ifFalse: [ 0 ])).
				pos := start0.
				[ pos + 16 <= endPos ] whileTrue: [
					bv := self loadV16U8: body + pos.
					hit := self
						       vecBitOrV16I8: (self vecBitOrV16I8: (self vecEqV16U8: bv with: vc0) with: (self vecEqV16U8: bv with: vc1))
						       with: (self vecBitOrV16I8: (self vecEqV16U8: bv with: vc2) with: (self vecEqV16U8: bv with: vc3)).
					(self unlikely: (self anyMaskV16I8: hit)) ifTrue: [
						j := 0.
						[ j < 16 ] whileTrue: [
							(table at: (body at: pos + j)) = k0Mapped ifTrue: [
								idx := 1.
								[ idx < keyLen and: [ (table at: (body at: pos + j + idx)) = (table at: (key at: idx)) ] ]
									whileTrue: [ idx := idx + 1 ].
								idx = keyLen ifTrue: [ ^ pos + j + 1 ] ].
							j := j + 1 ] ].
					pos := pos + 16 ].
				[ pos < endPos ] whileTrue: [
					(table at: (body at: pos)) = k0Mapped ifTrue: [
						idx := 1.
						[ idx < keyLen and: [ (table at: (body at: pos + idx)) = (table at: (key at: idx)) ] ]
							whileTrue: [ idx := idx + 1 ].
						idx = keyLen ifTrue: [ ^ pos + 1 ] ].
					pos := pos + 1 ].
				^ 0 ] ] ].
	pos := start0.
	[ pos < endPos ] whileTrue: [
		(table at: (body at: pos)) = k0Mapped ifTrue: [
			idx := 1.
			[ idx < keyLen and: [ (table at: (body at: pos + idx)) = (table at: (key at: idx)) ] ]
				whileTrue: [ idx := idx + 1 ].
			idx = keyLen ifTrue: [ ^ pos + 1 ] ].
		pos := pos + 1 ].
	^ 0
]

{ #category : 'kernels - bytes' }
LLVMIRSimdPrimitives >> firstDiffU8: a with: b length: n [
	<llvmirSimdKernel: 'llvmir_simd_first_diff_u8'>
	<simd: #v16u8>
	<llvmIntrinsic: #reduceOr>
	<returnTypeC: 'int64_t'>
	<var: #a type: 'const uint8_t *'>
	<var: #b type: 'const uint8_t *'>
	<var: #n type: 'int64_t'>
	| i off j d0 d1 va vb neq |
	<var: #i type: 'int64_t'>
	<var: #off type: 'int64_t'>
	<var: #j type: 'int64_t'>
	<var: #d0 type: 'v16i8'>
	<var: #d1 type: 'v16i8'>
	<var: #va type: 'v16u8'>
	<var: #vb type: 'v16u8'>
	<var: #neq type: 'v16i8'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 32 <= n ] whileTrue: [
			d0 := self vecNeqV16U8: (self loadV16U8: a + i) with: (self loadV16U8: b + i).
			d1 := self vecNeqV16U8: (self loadV16U8: a + i + 16) with: (self loadV16U8: b + i + 16).
			(self unlikely: (self anyMaskV16I8: (self vecBitOrV16I8: d0 with: d1))) ifTrue: [
				off := (self anyMaskV16I8: d0) ifTrue: [ i ] ifFalse: [ i + 16 ].
				j := 0.
				[ j < 16 ] whileTrue: [
					(a at: off + j) ~= (b at: off + j) ifTrue: [ ^ off + j ].
					j := j + 1 ] ].
			i := i + 32 ].
		[ i + 16 <= n ] whileTrue: [
			va := self loadV16U8: a + i.
			vb := self loadV16U8: b + i.
			neq := self vecNeqV16U8: va with: vb.
			(self unlikely: (self anyMaskV16I8: neq)) ifTrue: [
				j := 0.
				[ j < 16 ] whileTrue: [
					(a at: i + j) ~= (b at: i + j) ifTrue: [ ^ i + j ].
					j := j + 1 ] ].
			i := i + 16 ] ].
	[ i < n ] whileTrue: [
		(a at: i) ~= (b at: i) ifTrue: [ ^ i ].
		i := i + 1 ].
	^ n
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> i64: aValue [
	<doNotGenerate>
	^ aValue asInteger
]

{ #category : 'kernels - bytes' }
LLVMIRSimdPrimitives >> indexOfByte: p start: start0 length: n needle: needle [
	<llvmirSimdKernel: 'llvmir_simd_index_of_byte'>
	<simd: #v16u8>
	<llvmIntrinsic: #reduceOr>
	<returnTypeC: 'int64_t'>
	<var: #p type: 'const uint8_t *'>
	<var: #start0 type: 'int64_t'>
	<var: #n type: 'int64_t'>
	<var: #needle type: 'uint8_t'>
	| i off j vn e0 e1 v eq |
	<var: #i type: 'int64_t'>
	<var: #off type: 'int64_t'>
	<var: #j type: 'int64_t'>
	<var: #vn type: 'v16u8'>
	<var: #e0 type: 'v16i8'>
	<var: #e1 type: 'v16i8'>
	<var: #v type: 'v16u8'>
	<var: #eq type: 'v16i8'>
	i := start0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		vn := self splatV16U8: needle.
		self cppIf: (self defined: #'__wasm_simd128__') ifTrue: [ ] ifFalse: [
			[ i + 32 <= n ] whileTrue: [
				e0 := self vecEqV16U8: (self loadV16U8: p + i) with: vn.
				e1 := self vecEqV16U8: (self loadV16U8: p + i + 16) with: vn.
				(self unlikely: (self anyMaskV16I8: (self vecBitOrV16I8: e0 with: e1))) ifTrue: [
					off := (self anyMaskV16I8: e0) ifTrue: [ i ] ifFalse: [ i + 16 ].
					j := 0.
					[ j < 16 ] whileTrue: [
						(p at: off + j) = needle ifTrue: [ ^ off + j + 1 ].
						j := j + 1 ] ].
				i := i + 32 ] ].
		[ i + 16 <= n ] whileTrue: [
			v := self loadV16U8: p + i.
			eq := self vecEqV16U8: v with: vn.
			(self unlikely: (self anyMaskV16I8: eq)) ifTrue: [
				j := 0.
				[ j < 16 ] whileTrue: [
					(p at: i + j) = needle ifTrue: [ ^ i + j + 1 ].
					j := j + 1 ] ].
			i := i + 16 ] ].
	[ i < n ] whileTrue: [
		(p at: i) = needle ifTrue: [ ^ i + 1 ].
		i := i + 1 ].
	^ 0
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> isNullU8Ptr: ptr [
	<doNotGenerate>
	^ ptr isNil
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> loadV16U8: ptr [
	<doNotGenerate>
	^ LLVMIRSimdVector
		  kind: #v16u8
		  lanes: ((0 to: 15) collect: [ :k | ptr at: k ])
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> loadV2F64: ptr [
	<doNotGenerate>
	^ LLVMIRSimdVector
		  kind: #v2f64
		  lanes: ((0 to: 1) collect: [ :k | ptr at: k ])
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> loadV4F32: ptr [
	<doNotGenerate>
	^ LLVMIRSimdVector
		  kind: #v4f32
		  lanes: ((0 to: 3) collect: [ :k | ptr at: k ])
]

{ #category : 'kernels - shufflevector' }
LLVMIRSimdPrimitives >> maskedCopyTailU8: dst from: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_masked_copy_tail_u8'>
	<simd: #v16u8>
	<llvmIntrinsic: #maskedTail>
	<returnTypeC: 'void'>
	<var: #dst type: 'uint8_t *'>
	<var: #src type: 'const uint8_t *'>
	<var: #n type: 'int64_t'>
	| i rem v tail |
	<var: #i type: 'int64_t'>
	<var: #rem type: 'int64_t'>
	<var: #v type: 'v16u8'>
	<var: #tail type: 'v16u8'>
	(dst = src or: [ n <= 0 ]) ifTrue: [ ^ self ].
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 16 <= n ] whileTrue: [
			v := self loadV16U8: src + i.
			self storeV16U8: dst + i value: v.
			i := i + 16 ].
		rem := n - i.
		rem > 0 ifTrue: [
			tail := self maskedLoadV16U8: src + i count: rem.
			self maskedStoreV16U8: dst + i value: tail count: rem.
			i := n ] ].
	[ i < n ] whileTrue: [
		dst at: i put: (src at: i).
		i := i + 1 ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> maskedLoadV16U8: ptr count: rem [
	<doNotGenerate>
	^ LLVMIRSimdVector
		  kind: #v16u8
		  lanes: ((0 to: 15) collect: [ :k | k < rem ifTrue: [ ptr at: k ] ifFalse: [ 0 ] ])
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> maskedLoadV2F64: ptr count: rem [
	<doNotGenerate>
	^ LLVMIRSimdVector
		  kind: #v2f64
		  lanes: ((0 to: 1) collect: [ :k | k < rem ifTrue: [ ptr at: k ] ifFalse: [ 0.0 ] ])
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> maskedLoadV4F32: ptr count: rem [
	<doNotGenerate>
	^ LLVMIRSimdVector
		  kind: #v4f32
		  lanes: ((0 to: 3) collect: [ :k | k < rem ifTrue: [ ptr at: k ] ifFalse: [ self f32: 0.0 ] ])
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> maskedStoreV16U8: ptr value: vec count: rem [
	<doNotGenerate>
	0 to: rem - 1 do: [ :k | ptr at: k put: (vec at: k) ]
]

{ #category : 'kernels - shufflevector' }
LLVMIRSimdPrimitives >> reverseBytes: dst from: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_reverse_bytes'>
	<simd: #v16u8>
	<llvmIntrinsic: #shufflevector>
	<returnTypeC: 'void'>
	<var: #dst type: 'uint8_t *'>
	<var: #src type: 'const uint8_t *'>
	<var: #n type: 'int64_t'>
	| i lo hi tmp v rev |
	<var: #i type: 'int64_t'>
	<var: #lo type: 'int64_t'>
	<var: #hi type: 'int64_t'>
	<var: #tmp type: 'uint8_t'>
	<var: #v type: 'v16u8'>
	<var: #rev type: 'v16u8'>
	n <= 0 ifTrue: [ ^ self ].
	dst = src ifTrue: [
		lo := 0.
		hi := n - 1.
		self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
			[ lo + 16 <= (hi - 15) ] whileTrue: [
				v := self loadV16U8: dst + lo.
				rev := self loadV16U8: dst + (hi - 15).
				self storeV16U8: dst + lo value: (self shuffleV16U8: rev with: rev mask: #(15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0)).
				self storeV16U8: dst + (hi - 15) value: (self shuffleV16U8: v with: v mask: #(15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0)).
				lo := lo + 16.
				hi := hi - 16 ] ].
		[ lo < hi ] whileTrue: [
			tmp := dst at: lo.
			dst at: lo put: (dst at: hi).
			dst at: hi put: tmp.
			lo := lo + 1.
			hi := hi - 1 ].
		^ self ].
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 16 <= n ] whileTrue: [
			v := self loadV16U8: src + (n - i - 16).
			rev := self shuffleV16U8: v with: v mask: #(15 14 13 12 11 10 9 8 7 6 5 4 3 2 1 0).
			self storeV16U8: dst + i value: rev.
			i := i + 16 ] ].
	[ i < n ] whileTrue: [
		dst at: i put: (src at: n - 1 - i).
		i := i + 1 ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> shuffleV16U8: a with: b mask: indexArray [
	<doNotGenerate>
	^ a shuffleWith: b mask: indexArray
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> shuffleV2F64: a with: b mask: indexArray [
	<doNotGenerate>
	^ a shuffleWith: b mask: indexArray
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> shuffleV4F32: a with: b mask: indexArray [
	<doNotGenerate>
	^ a shuffleWith: b mask: indexArray
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> simAllocF32: count [
	<doNotGenerate>
	^ LLVMIRSimdPointer on: (Float32Array new: count)
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> simAllocF64: count [
	<doNotGenerate>
	^ LLVMIRSimdPointer on: (Float64Array new: count)
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> simAllocU8: count [
	<doNotGenerate>
	^ LLVMIRSimdPointer on: (ByteArray new: count)
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matAddM4x4F32: a with: b [
	<doNotGenerate>
	^ a matrixAdd: b f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matAddM4x4F64: a with: b [
	<doNotGenerate>
	^ a matrixAdd: b f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matLoadM2x2F32: ptr stride: stride [
	<doNotGenerate>
	^ LLVMIRSimdVector matrixLoadFrom: ptr rows: 2 cols: 2 stride: stride kind: #m2x2f32 f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matLoadM2x2F64: ptr stride: stride [
	<doNotGenerate>
	^ LLVMIRSimdVector matrixLoadFrom: ptr rows: 2 cols: 2 stride: stride kind: #m2x2f64 f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matLoadM3x3F32: ptr stride: stride [
	<doNotGenerate>
	^ LLVMIRSimdVector matrixLoadFrom: ptr rows: 3 cols: 3 stride: stride kind: #m3x3f32 f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matLoadM3x3F64: ptr stride: stride [
	<doNotGenerate>
	^ LLVMIRSimdVector matrixLoadFrom: ptr rows: 3 cols: 3 stride: stride kind: #m3x3f64 f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matLoadM4x1F32: ptr stride: stride [
	<doNotGenerate>
	^ LLVMIRSimdVector matrixLoadFrom: ptr rows: 4 cols: 1 stride: stride kind: #m4x1f32 f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matLoadM4x1F64: ptr stride: stride [
	<doNotGenerate>
	^ LLVMIRSimdVector matrixLoadFrom: ptr rows: 4 cols: 1 stride: stride kind: #m4x1f64 f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matLoadM4x4F32: ptr stride: stride [
	<doNotGenerate>
	^ LLVMIRSimdVector matrixLoadFrom: ptr rows: 4 cols: 4 stride: stride kind: #m4x4f32 f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matLoadM4x4F64: ptr stride: stride [
	<doNotGenerate>
	^ LLVMIRSimdVector matrixLoadFrom: ptr rows: 4 cols: 4 stride: stride kind: #m4x4f64 f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matMulM2x2F32: a with: b [
	<doNotGenerate>
	^ a matrixMultiplyWith: b rows: 2 inner: 2 cols: 2 kind: #m2x2f32 f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matMulM2x2F64: a with: b [
	<doNotGenerate>
	^ a matrixMultiplyWith: b rows: 2 inner: 2 cols: 2 kind: #m2x2f64 f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matMulM3x3F32: a with: b [
	<doNotGenerate>
	^ a matrixMultiplyWith: b rows: 3 inner: 3 cols: 3 kind: #m3x3f32 f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matMulM3x3F64: a with: b [
	<doNotGenerate>
	^ a matrixMultiplyWith: b rows: 3 inner: 3 cols: 3 kind: #m3x3f64 f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matMulM4x4By4x1F32: a with: v [
	<doNotGenerate>
	^ a matrixMultiplyWith: v rows: 4 inner: 4 cols: 1 kind: #m4x1f32 f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matMulM4x4By4x1F64: a with: v [
	<doNotGenerate>
	^ a matrixMultiplyWith: v rows: 4 inner: 4 cols: 1 kind: #m4x1f64 f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matMulM4x4F32: a with: b [
	<doNotGenerate>
	^ a matrixMultiplyWith: b rows: 4 inner: 4 cols: 4 kind: #m4x4f32 f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matMulM4x4F64: a with: b [
	<doNotGenerate>
	^ a matrixMultiplyWith: b rows: 4 inner: 4 cols: 4 kind: #m4x4f64 f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matScaleM4x4F32: a by: scalar [
	<doNotGenerate>
	^ a matrixScale: scalar f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matScaleM4x4F64: a by: scalar [
	<doNotGenerate>
	^ a matrixScale: scalar f32: false
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matStoreM2x2F32: mat to: ptr stride: stride [
	<doNotGenerate>
	mat matrixStoreTo: ptr rows: 2 cols: 2 stride: stride
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matStoreM2x2F64: mat to: ptr stride: stride [
	<doNotGenerate>
	mat matrixStoreTo: ptr rows: 2 cols: 2 stride: stride
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matStoreM3x3F32: mat to: ptr stride: stride [
	<doNotGenerate>
	mat matrixStoreTo: ptr rows: 3 cols: 3 stride: stride
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matStoreM3x3F64: mat to: ptr stride: stride [
	<doNotGenerate>
	mat matrixStoreTo: ptr rows: 3 cols: 3 stride: stride
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matStoreM4x1F32: mat to: ptr stride: stride [
	<doNotGenerate>
	mat matrixStoreTo: ptr rows: 4 cols: 1 stride: stride
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matStoreM4x1F64: mat to: ptr stride: stride [
	<doNotGenerate>
	mat matrixStoreTo: ptr rows: 4 cols: 1 stride: stride
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matStoreM4x4F32: mat to: ptr stride: stride [
	<doNotGenerate>
	mat matrixStoreTo: ptr rows: 4 cols: 4 stride: stride
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matStoreM4x4F64: mat to: ptr stride: stride [
	<doNotGenerate>
	mat matrixStoreTo: ptr rows: 4 cols: 4 stride: stride
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matTransposeM4x4F32: mat [
	<doNotGenerate>
	^ mat matrixTransposeRows: 4 cols: 4 kind: #m4x4f32
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> matTransposeM4x4F64: mat [
	<doNotGenerate>
	^ mat matrixTransposeRows: 4 cols: 4 kind: #m4x4f64
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> zeroM4x4F32 [
	<doNotGenerate>
	^ LLVMIRSimdVector zeroMatrixRows: 4 cols: 4 kind: #m4x4f32 f32: true
]

{ #category : 'simulation - matrix intrinsics' }
LLVMIRSimdPrimitives >> zeroM4x4F64 [
	<doNotGenerate>
	^ LLVMIRSimdVector zeroMatrixRows: 4 cols: 4 kind: #m4x4f64 f32: false
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat2x2MulF32: out with: a with: b [
	<llvmirSimdKernel: 'llvmir_simd_mat2x2_mul_f32'>
	<simd: #v4f32>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'float *'>
	<var: #a type: 'const float *'>
	<var: #b type: 'const float *'>
	| ma mb mc a00 a10 a01 a11 b00 b10 b01 b11 |
	<var: #ma type: 'm2x2f32'>
	<var: #mb type: 'm2x2f32'>
	<var: #mc type: 'm2x2f32'>
	<var: #a00 type: 'float'>
	<var: #a10 type: 'float'>
	<var: #a01 type: 'float'>
	<var: #a11 type: 'float'>
	<var: #b00 type: 'float'>
	<var: #b10 type: 'float'>
	<var: #b01 type: 'float'>
	<var: #b11 type: 'float'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM2x2F32: a stride: 2.
		mb := self matLoadM2x2F32: b stride: 2.
		mc := self matMulM2x2F32: ma with: mb.
		self matStoreM2x2F32: mc to: out stride: 2.
		^ self ].
	a00 := a at: 0.
	a10 := a at: 1.
	a01 := a at: 2.
	a11 := a at: 3.
	b00 := b at: 0.
	b10 := b at: 1.
	b01 := b at: 2.
	b11 := b at: 3.
	out at: 0 put: (self f32: (self f32: a00 * b00) + (self f32: a01 * b10)).
	out at: 1 put: (self f32: (self f32: a10 * b00) + (self f32: a11 * b10)).
	out at: 2 put: (self f32: (self f32: a00 * b01) + (self f32: a01 * b11)).
	out at: 3 put: (self f32: (self f32: a10 * b01) + (self f32: a11 * b11))
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat2x2MulF64: out with: a with: b [
	<llvmirSimdKernel: 'llvmir_simd_mat2x2_mul_f64'>
	<simd: #v2f64>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'double *'>
	<var: #a type: 'const double *'>
	<var: #b type: 'const double *'>
	| ma mb mc a00 a10 a01 a11 b00 b10 b01 b11 |
	<var: #ma type: 'm2x2f64'>
	<var: #mb type: 'm2x2f64'>
	<var: #mc type: 'm2x2f64'>
	<var: #a00 type: 'double'>
	<var: #a10 type: 'double'>
	<var: #a01 type: 'double'>
	<var: #a11 type: 'double'>
	<var: #b00 type: 'double'>
	<var: #b10 type: 'double'>
	<var: #b01 type: 'double'>
	<var: #b11 type: 'double'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM2x2F64: a stride: 2.
		mb := self matLoadM2x2F64: b stride: 2.
		mc := self matMulM2x2F64: ma with: mb.
		self matStoreM2x2F64: mc to: out stride: 2.
		^ self ].
	a00 := a at: 0.
	a10 := a at: 1.
	a01 := a at: 2.
	a11 := a at: 3.
	b00 := b at: 0.
	b10 := b at: 1.
	b01 := b at: 2.
	b11 := b at: 3.
	out at: 0 put: (a00 * b00) + (a01 * b10).
	out at: 1 put: (a10 * b00) + (a11 * b10).
	out at: 2 put: (a00 * b01) + (a01 * b11).
	out at: 3 put: (a10 * b01) + (a11 * b11)
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat3x3MulF32: out with: a with: b [
	<llvmirSimdKernel: 'llvmir_simd_mat3x3_mul_f32'>
	<simd: #v4f32>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'float *'>
	<var: #a type: 'const float *'>
	<var: #b type: 'const float *'>
	| ma mb mc tmp col row p sum |
	<var: #ma type: 'm3x3f32'>
	<var: #mb type: 'm3x3f32'>
	<var: #mc type: 'm3x3f32'>
	<var: #tmp declareC: 'float tmp[9]'>
	<var: #col type: 'int32_t'>
	<var: #row type: 'int32_t'>
	<var: #p type: 'int32_t'>
	<var: #sum type: 'float'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM3x3F32: a stride: 3.
		mb := self matLoadM3x3F32: b stride: 3.
		mc := self matMulM3x3F32: ma with: mb.
		self matStoreM3x3F32: mc to: out stride: 3.
		^ self ].
	tmp := self simAllocF32: 9.
	col := 0.
	[ col < 3 ] whileTrue: [
		row := 0.
		[ row < 3 ] whileTrue: [
			sum := self f32: (a at: row) * (b at: col * 3).
			p := 1.
			[ p < 3 ] whileTrue: [
				sum := self f32: sum + (self f32: (a at: (p * 3) + row) * (b at: (col * 3) + p)).
				p := p + 1 ].
			tmp at: (col * 3) + row put: sum.
			row := row + 1 ].
		col := col + 1 ].
	p := 0.
	[ p < 9 ] whileTrue: [
		out at: p put: (tmp at: p).
		p := p + 1 ]
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat3x3MulF64: out with: a with: b [
	<llvmirSimdKernel: 'llvmir_simd_mat3x3_mul_f64'>
	<simd: #v2f64>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'double *'>
	<var: #a type: 'const double *'>
	<var: #b type: 'const double *'>
	| ma mb mc tmp col row p sum |
	<var: #ma type: 'm3x3f64'>
	<var: #mb type: 'm3x3f64'>
	<var: #mc type: 'm3x3f64'>
	<var: #tmp declareC: 'double tmp[9]'>
	<var: #col type: 'int32_t'>
	<var: #row type: 'int32_t'>
	<var: #p type: 'int32_t'>
	<var: #sum type: 'double'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM3x3F64: a stride: 3.
		mb := self matLoadM3x3F64: b stride: 3.
		mc := self matMulM3x3F64: ma with: mb.
		self matStoreM3x3F64: mc to: out stride: 3.
		^ self ].
	tmp := self simAllocF64: 9.
	col := 0.
	[ col < 3 ] whileTrue: [
		row := 0.
		[ row < 3 ] whileTrue: [
			sum := (a at: row) * (b at: col * 3).
			p := 1.
			[ p < 3 ] whileTrue: [
				sum := sum + ((a at: (p * 3) + row) * (b at: (col * 3) + p)).
				p := p + 1 ].
			tmp at: (col * 3) + row put: sum.
			row := row + 1 ].
		col := col + 1 ].
	p := 0.
	[ p < 9 ] whileTrue: [
		out at: p put: (tmp at: p).
		p := p + 1 ]
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat4x4MulF32: out with: a with: b [
	<llvmirSimdKernel: 'llvmir_simd_mat4x4_mul_f32'>
	<simd: #v4f32>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'float *'>
	<var: #a type: 'const float *'>
	<var: #b type: 'const float *'>
	| ma mb mc tmp col row p sum |
	<var: #ma type: 'm4x4f32'>
	<var: #mb type: 'm4x4f32'>
	<var: #mc type: 'm4x4f32'>
	<var: #tmp declareC: 'float tmp[16]'>
	<var: #col type: 'int32_t'>
	<var: #row type: 'int32_t'>
	<var: #p type: 'int32_t'>
	<var: #sum type: 'float'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM4x4F32: a stride: 4.
		mb := self matLoadM4x4F32: b stride: 4.
		mc := self matMulM4x4F32: ma with: mb.
		self matStoreM4x4F32: mc to: out stride: 4.
		^ self ].
	tmp := self simAllocF32: 16.
	col := 0.
	[ col < 4 ] whileTrue: [
		row := 0.
		[ row < 4 ] whileTrue: [
			sum := self f32: (a at: row) * (b at: col * 4).
			p := 1.
			[ p < 4 ] whileTrue: [
				sum := self f32: sum + (self f32: (a at: (p * 4) + row) * (b at: (col * 4) + p)).
				p := p + 1 ].
			tmp at: (col * 4) + row put: sum.
			row := row + 1 ].
		col := col + 1 ].
	p := 0.
	[ p < 16 ] whileTrue: [
		out at: p put: (tmp at: p).
		p := p + 1 ]
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat4x4MulF64: out with: a with: b [
	<llvmirSimdKernel: 'llvmir_simd_mat4x4_mul_f64'>
	<simd: #v2f64>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'double *'>
	<var: #a type: 'const double *'>
	<var: #b type: 'const double *'>
	| ma mb mc tmp col row p sum |
	<var: #ma type: 'm4x4f64'>
	<var: #mb type: 'm4x4f64'>
	<var: #mc type: 'm4x4f64'>
	<var: #tmp declareC: 'double tmp[16]'>
	<var: #col type: 'int32_t'>
	<var: #row type: 'int32_t'>
	<var: #p type: 'int32_t'>
	<var: #sum type: 'double'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM4x4F64: a stride: 4.
		mb := self matLoadM4x4F64: b stride: 4.
		mc := self matMulM4x4F64: ma with: mb.
		self matStoreM4x4F64: mc to: out stride: 4.
		^ self ].
	tmp := self simAllocF64: 16.
	col := 0.
	[ col < 4 ] whileTrue: [
		row := 0.
		[ row < 4 ] whileTrue: [
			sum := (a at: row) * (b at: col * 4).
			p := 1.
			[ p < 4 ] whileTrue: [
				sum := sum + ((a at: (p * 4) + row) * (b at: (col * 4) + p)).
				p := p + 1 ].
			tmp at: (col * 4) + row put: sum.
			row := row + 1 ].
		col := col + 1 ].
	p := 0.
	[ p < 16 ] whileTrue: [
		out at: p put: (tmp at: p).
		p := p + 1 ]
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat4x4TransposeF32: out from: a [
	<llvmirSimdKernel: 'llvmir_simd_mat4x4_transpose_f32'>
	<simd: #v4f32>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'float *'>
	<var: #a type: 'const float *'>
	| ma mt col row tmp |
	<var: #ma type: 'm4x4f32'>
	<var: #mt type: 'm4x4f32'>
	<var: #col type: 'int32_t'>
	<var: #row type: 'int32_t'>
	<var: #tmp type: 'float'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM4x4F32: a stride: 4.
		mt := self matTransposeM4x4F32: ma.
		self matStoreM4x4F32: mt to: out stride: 4.
		^ self ].
	out = a ifTrue: [
		col := 0.
		[ col < 4 ] whileTrue: [
			row := col + 1.
			[ row < 4 ] whileTrue: [
				tmp := out at: (col * 4) + row.
				out at: (col * 4) + row put: (out at: (row * 4) + col).
				out at: (row * 4) + col put: tmp.
				row := row + 1 ].
			col := col + 1 ].
		^ self ].
	col := 0.
	[ col < 4 ] whileTrue: [
		row := 0.
		[ row < 4 ] whileTrue: [
			out at: (row * 4) + col put: (a at: (col * 4) + row).
			row := row + 1 ].
		col := col + 1 ]
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat4x4TransposeF64: out from: a [
	<llvmirSimdKernel: 'llvmir_simd_mat4x4_transpose_f64'>
	<simd: #v2f64>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'double *'>
	<var: #a type: 'const double *'>
	| ma mt col row tmp |
	<var: #ma type: 'm4x4f64'>
	<var: #mt type: 'm4x4f64'>
	<var: #col type: 'int32_t'>
	<var: #row type: 'int32_t'>
	<var: #tmp type: 'double'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM4x4F64: a stride: 4.
		mt := self matTransposeM4x4F64: ma.
		self matStoreM4x4F64: mt to: out stride: 4.
		^ self ].
	out = a ifTrue: [
		col := 0.
		[ col < 4 ] whileTrue: [
			row := col + 1.
			[ row < 4 ] whileTrue: [
				tmp := out at: (col * 4) + row.
				out at: (col * 4) + row put: (out at: (row * 4) + col).
				out at: (row * 4) + col put: tmp.
				row := row + 1 ].
			col := col + 1 ].
		^ self ].
	col := 0.
	[ col < 4 ] whileTrue: [
		row := 0.
		[ row < 4 ] whileTrue: [
			out at: (row * 4) + col put: (a at: (col * 4) + row).
			row := row + 1 ].
		col := col + 1 ]
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat4x4VecMulF32: out matrix: m vector: v [
	<llvmirSimdKernel: 'llvmir_simd_mat4x4_vec_mul_f32'>
	<simd: #v4f32>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'float *'>
	<var: #m type: 'const float *'>
	<var: #v type: 'const float *'>
	| ma mv mr v0 v1 v2 v3 r0 r1 r2 r3 |
	<var: #ma type: 'm4x4f32'>
	<var: #mv type: 'm4x1f32'>
	<var: #mr type: 'm4x1f32'>
	<var: #v0 type: 'float'>
	<var: #v1 type: 'float'>
	<var: #v2 type: 'float'>
	<var: #v3 type: 'float'>
	<var: #r0 type: 'float'>
	<var: #r1 type: 'float'>
	<var: #r2 type: 'float'>
	<var: #r3 type: 'float'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM4x4F32: m stride: 4.
		mv := self matLoadM4x1F32: v stride: 4.
		mr := self matMulM4x4By4x1F32: ma with: mv.
		self matStoreM4x1F32: mr to: out stride: 4.
		^ self ].
	v0 := v at: 0.
	v1 := v at: 1.
	v2 := v at: 2.
	v3 := v at: 3.
	r0 := self f32: (self f32: (self f32: (self f32: (m at: 0) * v0) + (self f32: (m at: 4) * v1)) + (self f32: (m at: 8) * v2)) + (self f32: (m at: 12) * v3).
	r1 := self f32: (self f32: (self f32: (self f32: (m at: 1) * v0) + (self f32: (m at: 5) * v1)) + (self f32: (m at: 9) * v2)) + (self f32: (m at: 13) * v3).
	r2 := self f32: (self f32: (self f32: (self f32: (m at: 2) * v0) + (self f32: (m at: 6) * v1)) + (self f32: (m at: 10) * v2)) + (self f32: (m at: 14) * v3).
	r3 := self f32: (self f32: (self f32: (self f32: (m at: 3) * v0) + (self f32: (m at: 7) * v1)) + (self f32: (m at: 11) * v2)) + (self f32: (m at: 15) * v3).
	out at: 0 put: r0.
	out at: 1 put: r1.
	out at: 2 put: r2.
	out at: 3 put: r3
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> mat4x4VecMulF64: out matrix: m vector: v [
	<llvmirSimdKernel: 'llvmir_simd_mat4x4_vec_mul_f64'>
	<simd: #v2f64>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'double *'>
	<var: #m type: 'const double *'>
	<var: #v type: 'const double *'>
	| ma mv mr v0 v1 v2 v3 r0 r1 r2 r3 |
	<var: #ma type: 'm4x4f64'>
	<var: #mv type: 'm4x1f64'>
	<var: #mr type: 'm4x1f64'>
	<var: #v0 type: 'double'>
	<var: #v1 type: 'double'>
	<var: #v2 type: 'double'>
	<var: #v3 type: 'double'>
	<var: #r0 type: 'double'>
	<var: #r1 type: 'double'>
	<var: #r2 type: 'double'>
	<var: #r3 type: 'double'>
	self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
		ma := self matLoadM4x4F64: m stride: 4.
		mv := self matLoadM4x1F64: v stride: 4.
		mr := self matMulM4x4By4x1F64: ma with: mv.
		self matStoreM4x1F64: mr to: out stride: 4.
		^ self ].
	v0 := v at: 0.
	v1 := v at: 1.
	v2 := v at: 2.
	v3 := v at: 3.
	r0 := (((m at: 0) * v0) + ((m at: 4) * v1)) + ((m at: 8) * v2) + ((m at: 12) * v3).
	r1 := (((m at: 1) * v0) + ((m at: 5) * v1)) + ((m at: 9) * v2) + ((m at: 13) * v3).
	r2 := (((m at: 2) * v0) + ((m at: 6) * v1)) + ((m at: 10) * v2) + ((m at: 14) * v3).
	r3 := (((m at: 3) * v0) + ((m at: 7) * v1)) + ((m at: 11) * v2) + ((m at: 15) * v3).
	out at: 0 put: r0.
	out at: 1 put: r1.
	out at: 2 put: r2.
	out at: 3 put: r3
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> matTransposeF32: out from: a rows: rows cols: cols [
	<llvmirSimdKernel: 'llvmir_simd_mat_transpose_f32'>
	<simd: #v4f32>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'float *'>
	<var: #a type: 'const float *'>
	<var: #rows type: 'int64_t'>
	<var: #cols type: 'int64_t'>
	| ib jb iLim jLim i j remStart rStart r col tmp blk1 blk2 mt |
	<var: #ib type: 'int64_t'>
	<var: #jb type: 'int64_t'>
	<var: #iLim type: 'int64_t'>
	<var: #jLim type: 'int64_t'>
	<var: #i type: 'int64_t'>
	<var: #j type: 'int64_t'>
	<var: #remStart type: 'int64_t'>
	<var: #rStart type: 'int64_t'>
	<var: #r type: 'int64_t'>
	<var: #col type: 'int64_t'>
	<var: #tmp type: 'float'>
	<var: #blk1 type: 'm4x4f32'>
	<var: #blk2 type: 'm4x4f32'>
	<var: #mt type: 'm4x4f32'>
	(rows <= 0 or: [ cols <= 0 ]) ifTrue: [ ^ self ].
	out = a ifTrue: [
		rows ~= cols ifTrue: [ ^ self ].
		j := 0.
		self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
			[ j + 4 <= rows ] whileTrue: [
				blk1 := self matLoadM4x4F32: a + ((j * rows) + j) stride: rows.
				mt := self matTransposeM4x4F32: blk1.
				self matStoreM4x4F32: mt to: out + ((j * rows) + j) stride: rows.
				i := j + 4.
				[ i + 4 <= rows ] whileTrue: [
					blk1 := self matLoadM4x4F32: a + ((j * rows) + i) stride: rows.
					blk2 := self matLoadM4x4F32: a + ((i * rows) + j) stride: rows.
					self matStoreM4x4F32: (self matTransposeM4x4F32: blk1) to: out + ((i * rows) + j) stride: rows.
					self matStoreM4x4F32: (self matTransposeM4x4F32: blk2) to: out + ((j * rows) + i) stride: rows.
					i := i + 4 ].
				j := j + 4 ] ].
		remStart := j.
		col := 0.
		[ col < rows ] whileTrue: [
			rStart := col < remStart ifTrue: [ remStart ] ifFalse: [ col + 1 ].
			r := rStart.
			[ r < rows ] whileTrue: [
				tmp := out at: (col * rows) + r.
				out at: (col * rows) + r put: (out at: (r * rows) + col).
				out at: (r * rows) + col put: tmp.
				r := r + 1 ].
			col := col + 1 ].
		^ self ].
	jb := 0.
	[ jb < cols ] whileTrue: [
		jLim := jb + 32 < cols ifTrue: [ jb + 32 ] ifFalse: [ cols ].
		ib := 0.
		[ ib < rows ] whileTrue: [
			iLim := ib + 32 < rows ifTrue: [ ib + 32 ] ifFalse: [ rows ].
			j := jb.
			self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
				[ j + 4 <= jLim ] whileTrue: [
					i := ib.
					[ i + 4 <= iLim ] whileTrue: [
						blk1 := self matLoadM4x4F32: a + ((j * rows) + i) stride: rows.
						mt := self matTransposeM4x4F32: blk1.
						self matStoreM4x4F32: mt to: out + ((i * cols) + j) stride: cols.
						i := i + 4 ].
					[ i < iLim ] whileTrue: [
						out at: (i * cols) + j put: (a at: (j * rows) + i).
						out at: (i * cols) + j + 1 put: (a at: ((j + 1) * rows) + i).
						out at: (i * cols) + j + 2 put: (a at: ((j + 2) * rows) + i).
						out at: (i * cols) + j + 3 put: (a at: ((j + 3) * rows) + i).
						i := i + 1 ].
					j := j + 4 ] ].
			[ j < jLim ] whileTrue: [
				i := ib.
				[ i < iLim ] whileTrue: [
					out at: (i * cols) + j put: (a at: (j * rows) + i).
					i := i + 1 ].
				j := j + 1 ].
			ib := ib + 32 ].
		jb := jb + 32 ]
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> matTransposeF64: out from: a rows: rows cols: cols [
	<llvmirSimdKernel: 'llvmir_simd_mat_transpose_f64'>
	<simd: #v2f64>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #out type: 'double *'>
	<var: #a type: 'const double *'>
	<var: #rows type: 'int64_t'>
	<var: #cols type: 'int64_t'>
	| ib jb iLim jLim i j remStart rStart r col tmp blk1 blk2 mt |
	<var: #ib type: 'int64_t'>
	<var: #jb type: 'int64_t'>
	<var: #iLim type: 'int64_t'>
	<var: #jLim type: 'int64_t'>
	<var: #i type: 'int64_t'>
	<var: #j type: 'int64_t'>
	<var: #remStart type: 'int64_t'>
	<var: #rStart type: 'int64_t'>
	<var: #r type: 'int64_t'>
	<var: #col type: 'int64_t'>
	<var: #tmp type: 'double'>
	<var: #blk1 type: 'm4x4f64'>
	<var: #blk2 type: 'm4x4f64'>
	<var: #mt type: 'm4x4f64'>
	(rows <= 0 or: [ cols <= 0 ]) ifTrue: [ ^ self ].
	out = a ifTrue: [
		rows ~= cols ifTrue: [ ^ self ].
		j := 0.
		self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
			[ j + 4 <= rows ] whileTrue: [
				blk1 := self matLoadM4x4F64: a + ((j * rows) + j) stride: rows.
				mt := self matTransposeM4x4F64: blk1.
				self matStoreM4x4F64: mt to: out + ((j * rows) + j) stride: rows.
				i := j + 4.
				[ i + 4 <= rows ] whileTrue: [
					blk1 := self matLoadM4x4F64: a + ((j * rows) + i) stride: rows.
					blk2 := self matLoadM4x4F64: a + ((i * rows) + j) stride: rows.
					self matStoreM4x4F64: (self matTransposeM4x4F64: blk1) to: out + ((i * rows) + j) stride: rows.
					self matStoreM4x4F64: (self matTransposeM4x4F64: blk2) to: out + ((j * rows) + i) stride: rows.
					i := i + 4 ].
				j := j + 4 ] ].
		remStart := j.
		col := 0.
		[ col < rows ] whileTrue: [
			rStart := col < remStart ifTrue: [ remStart ] ifFalse: [ col + 1 ].
			r := rStart.
			[ r < rows ] whileTrue: [
				tmp := out at: (col * rows) + r.
				out at: (col * rows) + r put: (out at: (r * rows) + col).
				out at: (r * rows) + col put: tmp.
				r := r + 1 ].
			col := col + 1 ].
		^ self ].
	jb := 0.
	[ jb < cols ] whileTrue: [
		jLim := jb + 32 < cols ifTrue: [ jb + 32 ] ifFalse: [ cols ].
		ib := 0.
		[ ib < rows ] whileTrue: [
			iLim := ib + 32 < rows ifTrue: [ ib + 32 ] ifFalse: [ rows ].
			j := jb.
			self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
				[ j + 4 <= jLim ] whileTrue: [
					i := ib.
					[ i + 4 <= iLim ] whileTrue: [
						blk1 := self matLoadM4x4F64: a + ((j * rows) + i) stride: rows.
						mt := self matTransposeM4x4F64: blk1.
						self matStoreM4x4F64: mt to: out + ((i * cols) + j) stride: cols.
						i := i + 4 ].
					[ i < iLim ] whileTrue: [
						out at: (i * cols) + j put: (a at: (j * rows) + i).
						out at: (i * cols) + j + 1 put: (a at: ((j + 1) * rows) + i).
						out at: (i * cols) + j + 2 put: (a at: ((j + 2) * rows) + i).
						out at: (i * cols) + j + 3 put: (a at: ((j + 3) * rows) + i).
						i := i + 1 ].
					j := j + 4 ] ].
			[ j < jLim ] whileTrue: [
				i := ib.
				[ i < iLim ] whileTrue: [
					out at: (i * cols) + j put: (a at: (j * rows) + i).
					i := i + 1 ].
				j := j + 1 ].
			ib := ib + 32 ].
		jb := jb + 32 ]
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> gemmF32: c a: a b: b m: m n: n k: k alpha: alpha beta: beta transA: transA transB: transB [
	<llvmirSimdKernel: 'llvmir_simd_gemm_f32'>
	<simd: #v4f32>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #c type: 'float *'>
	<var: #a type: 'const float *'>
	<var: #b type: 'const float *'>
	<var: #m type: 'int64_t'>
	<var: #n type: 'int64_t'>
	<var: #k type: 'int64_t'>
	<var: #alpha type: 'float'>
	<var: #beta type: 'float'>
	<var: #transA type: 'int32_t'>
	<var: #transB type: 'int32_t'>
	| idx total ib jb iLim jLim i j p sum ai bj ma mb mc acc tile a0 a1 a2 a3 bv tc s0 s1 s2 s3 |
	<var: #idx type: 'int64_t'>
	<var: #total type: 'int64_t'>
	<var: #ib type: 'int64_t'>
	<var: #jb type: 'int64_t'>
	<var: #iLim type: 'int64_t'>
	<var: #jLim type: 'int64_t'>
	<var: #i type: 'int64_t'>
	<var: #j type: 'int64_t'>
	<var: #p type: 'int64_t'>
	<var: #sum type: 'float'>
	<var: #ai type: 'float'>
	<var: #bj type: 'float'>
	<var: #ma type: 'm4x4f32'>
	<var: #mb type: 'm4x4f32'>
	<var: #mc type: 'm4x4f32'>
	<var: #acc type: 'm4x4f32'>
	<var: #tile declareC: 'float tile[16]'>
	<var: #a0 type: 'float'>
	<var: #a1 type: 'float'>
	<var: #a2 type: 'float'>
	<var: #a3 type: 'float'>
	<var: #bv type: 'float'>
	<var: #tc type: 'int64_t'>
	<var: #s0 type: 'float'>
	<var: #s1 type: 'float'>
	<var: #s2 type: 'float'>
	<var: #s3 type: 'float'>
	(m <= 0 or: [ n <= 0 ]) ifTrue: [ ^ self ].
	(k <= 0 or: [ alpha = (self f32: 0.0) ]) ifTrue: [
		total := m * n.
		idx := 0.
		beta = (self f32: 0.0)
			ifTrue: [
				[ idx < total ] whileTrue: [
					c at: idx put: (self f32: 0.0).
					idx := idx + 1 ] ]
			ifFalse: [
				[ idx < total ] whileTrue: [
					c at: idx put: (self f32: beta * (c at: idx)).
					idx := idx + 1 ] ].
		^ self ].
	jb := 0.
	[ jb < n ] whileTrue: [
		jLim := jb + 32 < n ifTrue: [ jb + 32 ] ifFalse: [ n ].
		ib := 0.
		[ ib < m ] whileTrue: [
			iLim := ib + 32 < m ifTrue: [ ib + 32 ] ifFalse: [ m ].
			j := jb.
			self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
				tile := self simAllocF32: 16.
				[ j + 4 <= jLim ] whileTrue: [
					i := ib.
					[ i + 4 <= iLim ] whileTrue: [
						acc := self zeroM4x4F32.
						p := 0.
						[ p + 4 <= k ] whileTrue: [
							ma := transA = 0
								      ifTrue: [ self matLoadM4x4F32: a + ((p * m) + i) stride: m ]
								      ifFalse: [ self matTransposeM4x4F32: (self matLoadM4x4F32: a + ((i * k) + p) stride: k) ].
							mb := transB = 0
								      ifTrue: [ self matLoadM4x4F32: b + ((j * k) + p) stride: k ]
								      ifFalse: [ self matTransposeM4x4F32: (self matLoadM4x4F32: b + ((p * n) + j) stride: n) ].
							acc := self matAddM4x4F32: acc with: (self matMulM4x4F32: ma with: mb).
							p := p + 4 ].
						p < k ifTrue: [
							self matStoreM4x4F32: acc to: tile stride: 4.
							[ p < k ] whileTrue: [
								transA = 0
									ifTrue: [
										a0 := a at: (p * m) + i.
										a1 := a at: (p * m) + i + 1.
										a2 := a at: (p * m) + i + 2.
										a3 := a at: (p * m) + i + 3 ]
									ifFalse: [
										a0 := a at: (i * k) + p.
										a1 := a at: ((i + 1) * k) + p.
										a2 := a at: ((i + 2) * k) + p.
										a3 := a at: ((i + 3) * k) + p ].
								tc := 0.
								[ tc < 4 ] whileTrue: [
									bv := transB = 0
										      ifTrue: [ b at: ((j + tc) * k) + p ]
										      ifFalse: [ b at: (p * n) + j + tc ].
									tile at: (tc * 4) put: (self f32: (tile at: (tc * 4)) + (self f32: a0 * bv)).
									tile at: (tc * 4) + 1 put: (self f32: (tile at: (tc * 4) + 1) + (self f32: a1 * bv)).
									tile at: (tc * 4) + 2 put: (self f32: (tile at: (tc * 4) + 2) + (self f32: a2 * bv)).
									tile at: (tc * 4) + 3 put: (self f32: (tile at: (tc * 4) + 3) + (self f32: a3 * bv)).
									tc := tc + 1 ].
								p := p + 1 ].
							acc := self matLoadM4x4F32: tile stride: 4 ].
						acc := self matScaleM4x4F32: acc by: alpha.
						beta ~= (self f32: 0.0) ifTrue: [
							mc := self matLoadM4x4F32: c + ((j * m) + i) stride: m.
							acc := self matAddM4x4F32: acc with: (self matScaleM4x4F32: mc by: beta) ].
						self matStoreM4x4F32: acc to: c + ((j * m) + i) stride: m.
						i := i + 4 ].
					[ i < iLim ] whileTrue: [
						s0 := self f32: 0.0.
						s1 := self f32: 0.0.
						s2 := self f32: 0.0.
						s3 := self f32: 0.0.
						p := 0.
						[ p < k ] whileTrue: [
							ai := transA = 0
								      ifTrue: [ a at: (p * m) + i ]
								      ifFalse: [ a at: (i * k) + p ].
							transB = 0
								ifTrue: [
									s0 := self f32: s0 + (self f32: ai * (b at: (j * k) + p)).
									s1 := self f32: s1 + (self f32: ai * (b at: ((j + 1) * k) + p)).
									s2 := self f32: s2 + (self f32: ai * (b at: ((j + 2) * k) + p)).
									s3 := self f32: s3 + (self f32: ai * (b at: ((j + 3) * k) + p)) ]
								ifFalse: [
									s0 := self f32: s0 + (self f32: ai * (b at: (p * n) + j)).
									s1 := self f32: s1 + (self f32: ai * (b at: (p * n) + j + 1)).
									s2 := self f32: s2 + (self f32: ai * (b at: (p * n) + j + 2)).
									s3 := self f32: s3 + (self f32: ai * (b at: (p * n) + j + 3)) ].
							p := p + 1 ].
						beta = (self f32: 0.0)
							ifTrue: [
								c at: (j * m) + i put: (self f32: alpha * s0).
								c at: ((j + 1) * m) + i put: (self f32: alpha * s1).
								c at: ((j + 2) * m) + i put: (self f32: alpha * s2).
								c at: ((j + 3) * m) + i put: (self f32: alpha * s3) ]
							ifFalse: [
								c at: (j * m) + i put: (self f32: (self f32: alpha * s0) + (self f32: beta * (c at: (j * m) + i))).
								c at: ((j + 1) * m) + i put: (self f32: (self f32: alpha * s1) + (self f32: beta * (c at: ((j + 1) * m) + i))).
								c at: ((j + 2) * m) + i put: (self f32: (self f32: alpha * s2) + (self f32: beta * (c at: ((j + 2) * m) + i))).
								c at: ((j + 3) * m) + i put: (self f32: (self f32: alpha * s3) + (self f32: beta * (c at: ((j + 3) * m) + i))) ].
						i := i + 1 ].
					j := j + 4 ] ].
			[ j < jLim ] whileTrue: [
				i := ib.
				[ i < iLim ] whileTrue: [
					sum := self f32: 0.0.
					p := 0.
					[ p < k ] whileTrue: [
						ai := transA = 0
							      ifTrue: [ a at: (p * m) + i ]
							      ifFalse: [ a at: (i * k) + p ].
						bj := transB = 0
							      ifTrue: [ b at: (j * k) + p ]
							      ifFalse: [ b at: (p * n) + j ].
						sum := self f32: sum + (self f32: ai * bj).
						p := p + 1 ].
					beta = (self f32: 0.0)
						ifTrue: [ c at: (j * m) + i put: (self f32: alpha * sum) ]
						ifFalse: [ c at: (j * m) + i put: (self f32: (self f32: alpha * sum) + (self f32: beta * (c at: (j * m) + i))) ].
					i := i + 1 ].
				j := j + 1 ].
			ib := ib + 32 ].
		jb := jb + 32 ]
]

{ #category : 'kernels - matrix' }
LLVMIRSimdPrimitives >> gemmF64: c a: a b: b m: m n: n k: k alpha: alpha beta: beta transA: transA transB: transB [
	<llvmirSimdKernel: 'llvmir_simd_gemm_f64'>
	<simd: #v2f64>
	<llvmIntrinsic: #matrix>
	<returnTypeC: 'void'>
	<var: #c type: 'double *'>
	<var: #a type: 'const double *'>
	<var: #b type: 'const double *'>
	<var: #m type: 'int64_t'>
	<var: #n type: 'int64_t'>
	<var: #k type: 'int64_t'>
	<var: #alpha type: 'double'>
	<var: #beta type: 'double'>
	<var: #transA type: 'int32_t'>
	<var: #transB type: 'int32_t'>
	| idx total ib jb iLim jLim i j p sum ai bj ma mb mc acc tile a0 a1 a2 a3 bv tc s0 s1 s2 s3 |
	<var: #idx type: 'int64_t'>
	<var: #total type: 'int64_t'>
	<var: #ib type: 'int64_t'>
	<var: #jb type: 'int64_t'>
	<var: #iLim type: 'int64_t'>
	<var: #jLim type: 'int64_t'>
	<var: #i type: 'int64_t'>
	<var: #j type: 'int64_t'>
	<var: #p type: 'int64_t'>
	<var: #sum type: 'double'>
	<var: #ai type: 'double'>
	<var: #bj type: 'double'>
	<var: #ma type: 'm4x4f64'>
	<var: #mb type: 'm4x4f64'>
	<var: #mc type: 'm4x4f64'>
	<var: #acc type: 'm4x4f64'>
	<var: #tile declareC: 'double tile[16]'>
	<var: #a0 type: 'double'>
	<var: #a1 type: 'double'>
	<var: #a2 type: 'double'>
	<var: #a3 type: 'double'>
	<var: #bv type: 'double'>
	<var: #tc type: 'int64_t'>
	<var: #s0 type: 'double'>
	<var: #s1 type: 'double'>
	<var: #s2 type: 'double'>
	<var: #s3 type: 'double'>
	(m <= 0 or: [ n <= 0 ]) ifTrue: [ ^ self ].
	(k <= 0 or: [ alpha = 0.0 ]) ifTrue: [
		total := m * n.
		idx := 0.
		beta = 0.0
			ifTrue: [
				[ idx < total ] whileTrue: [
					c at: idx put: 0.0.
					idx := idx + 1 ] ]
			ifFalse: [
				[ idx < total ] whileTrue: [
					c at: idx put: beta * (c at: idx).
					idx := idx + 1 ] ].
		^ self ].
	jb := 0.
	[ jb < n ] whileTrue: [
		jLim := jb + 32 < n ifTrue: [ jb + 32 ] ifFalse: [ n ].
		ib := 0.
		[ ib < m ] whileTrue: [
			iLim := ib + 32 < m ifTrue: [ ib + 32 ] ifFalse: [ m ].
			j := jb.
			self cppIf: #'LLVMIR_HAVE_MATRIX' ifTrue: [
				tile := self simAllocF64: 16.
				[ j + 4 <= jLim ] whileTrue: [
					i := ib.
					[ i + 4 <= iLim ] whileTrue: [
						acc := self zeroM4x4F64.
						p := 0.
						[ p + 4 <= k ] whileTrue: [
							ma := transA = 0
								      ifTrue: [ self matLoadM4x4F64: a + ((p * m) + i) stride: m ]
								      ifFalse: [ self matTransposeM4x4F64: (self matLoadM4x4F64: a + ((i * k) + p) stride: k) ].
							mb := transB = 0
								      ifTrue: [ self matLoadM4x4F64: b + ((j * k) + p) stride: k ]
								      ifFalse: [ self matTransposeM4x4F64: (self matLoadM4x4F64: b + ((p * n) + j) stride: n) ].
							acc := self matAddM4x4F64: acc with: (self matMulM4x4F64: ma with: mb).
							p := p + 4 ].
						p < k ifTrue: [
							self matStoreM4x4F64: acc to: tile stride: 4.
							[ p < k ] whileTrue: [
								transA = 0
									ifTrue: [
										a0 := a at: (p * m) + i.
										a1 := a at: (p * m) + i + 1.
										a2 := a at: (p * m) + i + 2.
										a3 := a at: (p * m) + i + 3 ]
									ifFalse: [
										a0 := a at: (i * k) + p.
										a1 := a at: ((i + 1) * k) + p.
										a2 := a at: ((i + 2) * k) + p.
										a3 := a at: ((i + 3) * k) + p ].
								tc := 0.
								[ tc < 4 ] whileTrue: [
									bv := transB = 0
										      ifTrue: [ b at: ((j + tc) * k) + p ]
										      ifFalse: [ b at: (p * n) + j + tc ].
									tile at: (tc * 4) put: (tile at: (tc * 4)) + (a0 * bv).
									tile at: (tc * 4) + 1 put: (tile at: (tc * 4) + 1) + (a1 * bv).
									tile at: (tc * 4) + 2 put: (tile at: (tc * 4) + 2) + (a2 * bv).
									tile at: (tc * 4) + 3 put: (tile at: (tc * 4) + 3) + (a3 * bv).
									tc := tc + 1 ].
								p := p + 1 ].
							acc := self matLoadM4x4F64: tile stride: 4 ].
						acc := self matScaleM4x4F64: acc by: alpha.
						beta ~= 0.0 ifTrue: [
							mc := self matLoadM4x4F64: c + ((j * m) + i) stride: m.
							acc := self matAddM4x4F64: acc with: (self matScaleM4x4F64: mc by: beta) ].
						self matStoreM4x4F64: acc to: c + ((j * m) + i) stride: m.
						i := i + 4 ].
					[ i < iLim ] whileTrue: [
						s0 := 0.0.
						s1 := 0.0.
						s2 := 0.0.
						s3 := 0.0.
						p := 0.
						[ p < k ] whileTrue: [
							ai := transA = 0
								      ifTrue: [ a at: (p * m) + i ]
								      ifFalse: [ a at: (i * k) + p ].
							transB = 0
								ifTrue: [
									s0 := s0 + (ai * (b at: (j * k) + p)).
									s1 := s1 + (ai * (b at: ((j + 1) * k) + p)).
									s2 := s2 + (ai * (b at: ((j + 2) * k) + p)).
									s3 := s3 + (ai * (b at: ((j + 3) * k) + p)) ]
								ifFalse: [
									s0 := s0 + (ai * (b at: (p * n) + j)).
									s1 := s1 + (ai * (b at: (p * n) + j + 1)).
									s2 := s2 + (ai * (b at: (p * n) + j + 2)).
									s3 := s3 + (ai * (b at: (p * n) + j + 3)) ].
							p := p + 1 ].
						beta = 0.0
							ifTrue: [
								c at: (j * m) + i put: alpha * s0.
								c at: ((j + 1) * m) + i put: alpha * s1.
								c at: ((j + 2) * m) + i put: alpha * s2.
								c at: ((j + 3) * m) + i put: alpha * s3 ]
							ifFalse: [
								c at: (j * m) + i put: (alpha * s0) + (beta * (c at: (j * m) + i)).
								c at: ((j + 1) * m) + i put: (alpha * s1) + (beta * (c at: ((j + 1) * m) + i)).
								c at: ((j + 2) * m) + i put: (alpha * s2) + (beta * (c at: ((j + 2) * m) + i)).
								c at: ((j + 3) * m) + i put: (alpha * s3) + (beta * (c at: ((j + 3) * m) + i)) ].
						i := i + 1 ].
					j := j + 4 ] ].
			[ j < jLim ] whileTrue: [
				i := ib.
				[ i < iLim ] whileTrue: [
					sum := 0.0.
					p := 0.
					[ p < k ] whileTrue: [
						ai := transA = 0
							      ifTrue: [ a at: (p * m) + i ]
							      ifFalse: [ a at: (i * k) + p ].
						bj := transB = 0
							      ifTrue: [ b at: (j * k) + p ]
							      ifFalse: [ b at: (p * n) + j ].
						sum := sum + (ai * bj).
						p := p + 1 ].
					beta = 0.0
						ifTrue: [ c at: (j * m) + i put: alpha * sum ]
						ifFalse: [ c at: (j * m) + i put: (alpha * sum) + (beta * (c at: (j * m) + i)) ].
					i := i + 1 ].
				j := j + 1 ].
			ib := ib + 32 ].
		jb := jb + 32 ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> splatV16U8: aByte [
	<doNotGenerate>
	^ LLVMIRSimdVector splat: (aByte bitAnd: 255) kind: #v16u8 width: 16
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> splatV2F64: aDouble [
	<doNotGenerate>
	^ LLVMIRSimdVector splat: aDouble asFloat kind: #v2f64 width: 2
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> splatV4F32: aFloat [
	<doNotGenerate>
	^ LLVMIRSimdVector splat: (self f32: aFloat) kind: #v4f32 width: 4
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> storeV16U8: ptr value: vec [
	<doNotGenerate>
	0 to: 15 do: [ :k | ptr at: k put: (vec at: k) ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> extractLaneV2F64: vec at: laneIndex [
	<doNotGenerate>
	^ vec at: laneIndex
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> extractLaneV4F32: vec at: laneIndex [
	<doNotGenerate>
	^ vec at: laneIndex
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> u32Const: anInteger [
	<doNotGenerate>
	^ anInteger bitAnd: 16rFFFFFFFF
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> u8: anInteger [
	<doNotGenerate>
	^ anInteger bitAnd: 255
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> unlikely: aBoolean [
	<doNotGenerate>
	^ aBoolean
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecAddV2F64: a with: b [
	<doNotGenerate>
	^ a f64Add: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecAddV4F32: a with: b [
	<doNotGenerate>
	^ a f32Add: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecBitNotV4I32: a [
	<doNotGenerate>
	^ a bitNotI32
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecBitOrV16I8: a with: b [
	<doNotGenerate>
	^ a bitOr: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecBitOrV4I32: a with: b [
	<doNotGenerate>
	^ a bitOr: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecEqV16U8: a with: b [
	<doNotGenerate>
	^ a u8EqMask: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecEqV4F32: a with: b [
	<doNotGenerate>
	^ a f32EqMask: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMulV2F64: a with: b [
	<doNotGenerate>
	^ a f64Mul: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMulV4F32: a with: b [
	<doNotGenerate>
	^ a f32Mul: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecNeqV16U8: a with: b [
	<doNotGenerate>
	^ a u8NeqMask: b
]
