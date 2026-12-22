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

		'15. BitBltPlugin ARGB32 kernels (solid fill, Rule 3 copy, Rule 34 premultiplied alpha-blend)'
		#bitbltFillU32:pitch:fill:width:height:
		#bitbltCopyU32:dstPitch:src:srcPitch:width:height:vDir:hDir:
		#bitbltBlend34U32:dstPitch:src:srcPitch:width:height:

		'16. Matrix2x3Plugin 2D affine point/rectangle/compose kernels'
		#m23TransformPoint:matrix:x:y:
		#m23TransformRect:matrix:ox:oy:cx:cy:
		#m23Compose:m1:m2:

		'17. LargeIntegers 32-bit limb kernels'
		#liCmpU32:with:length:
		#liAddU32:short:shortLen:long:longLen:
		#liSubU32:small:smallLen:large:largeLen:
		#liMulU32:short:shortLen:long:longLen:
		#liBitAndU32:short:shortLen:long:
		#liBitOrU32:short:shortLen:long:longLen:
		#liBitXorU32:short:shortLen:long:longLen:

		'18. Bulk WordArray (u32), IntegerArray (i32) & Float64Array (f64) kernels (SimdBulkVM)'
		#u32Sum:length:
		#u32Min:length:
		#u32Max:length:
		#u32Axpy:x:alpha:length:
		#u32BitAnd:with:length:
		#u32BitOr:with:length:
		#u32BitXor:with:length:
		#u32Ctpop:length:
		#u32Hash:length:
		#i32Sum:length:
		#i32Min:length:
		#i32Max:length:
		#i32Axpy:x:alpha:length:
		#f64Sum:length:
		#f64Min:length:
		#f64Max:length:
		#f64Axpy:x:alpha:length:
		#f64Hash:length:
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

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> bitXorU32: a with: b [
	<doNotGenerate>
	^ (a bitAnd: 16rFFFFFFFF) bitXor: (b bitAnd: 16rFFFFFFFF)
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> extractLaneV4I32: vec at: laneIndex [
	<doNotGenerate>
	^ vec at: laneIndex
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> extractLaneV4U32: vec at: laneIndex [
	<doNotGenerate>
	^ vec at: laneIndex
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> i32: anInteger [
	<doNotGenerate>
	| u |
	u := anInteger bitAnd: 16rFFFFFFFF.
	^ u >= 16r80000000
		  ifTrue: [ u - 16r100000000 ]
		  ifFalse: [ u ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> i64: anInteger [
	<doNotGenerate>
	| u |
	u := anInteger bitAnd: 16rFFFFFFFFFFFFFFFF.
	^ u >= 16r8000000000000000
		  ifTrue: [ u - 16r10000000000000000 ]
		  ifFalse: [ u ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> loadV4I32: ptr [
	<doNotGenerate>
	^ LLVMIRSimdVector
		  kind: #v4i32
		  lanes: ((0 to: 3) collect: [ :k | self i32: (ptr at: k) ])
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> loadV4U32: ptr [
	<doNotGenerate>
	^ LLVMIRSimdVector
		  kind: #v4u32
		  lanes: ((0 to: 3) collect: [ :k | self u32: (ptr at: k) ])
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> lshr: value by: shiftCount [
	<doNotGenerate>
	^ (value bitAnd: 16rFFFFFFFFFFFFFFFF) bitShift: shiftCount negated
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> lshrU32: value by: shiftCount [
	<doNotGenerate>
	^ (value bitAnd: 16rFFFFFFFF) bitShift: shiftCount negated
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> shl: value by: shiftCount [
	<doNotGenerate>
	^ (value bitShift: shiftCount) bitAnd: 16rFFFFFFFFFFFFFFFF
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> shlU32: value by: shiftCount [
	<doNotGenerate>
	^ ((value bitAnd: 16rFFFFFFFF) bitShift: shiftCount) bitAnd: 16rFFFFFFFF
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> signbitF64: aDouble [
	<doNotGenerate>
	^ aDouble asFloat signBit
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> simAllocU32: count [
	<doNotGenerate>
	^ LLVMIRSimdPointer on: (WordArray new: count)
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> splatV4I32: anInt32 [
	<doNotGenerate>
	^ LLVMIRSimdVector splat: (self i32: anInt32) kind: #v4i32 width: 4
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> splatV4U32: aUInt32 [
	<doNotGenerate>
	^ LLVMIRSimdVector splat: (self u32: aUInt32) kind: #v4u32 width: 4
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> storeV2F64: ptr value: vec [
	<doNotGenerate>
	0 to: 1 do: [ :k | ptr at: k put: (vec at: k) ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> storeV4I32: ptr value: vec [
	<doNotGenerate>
	0 to: 3 do: [ :k | ptr at: k put: (self i32: (vec at: k)) ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> storeV4U32: ptr value: vec [
	<doNotGenerate>
	0 to: 3 do: [ :k | ptr at: k put: (self u32: (vec at: k)) ]
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> subU64: a by: b [
	<doNotGenerate>
	^ ((a bitAnd: 16rFFFFFFFFFFFFFFFF) - (b bitAnd: 16rFFFFFFFFFFFFFFFF)) bitAnd: 16rFFFFFFFFFFFFFFFF
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> u32: anInteger [
	<doNotGenerate>
	^ anInteger bitAnd: 16rFFFFFFFF
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> u64: anInteger [
	<doNotGenerate>
	^ anInteger bitAnd: 16rFFFFFFFFFFFFFFFF
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> u64Const: anInteger [
	<doNotGenerate>
	^ anInteger bitAnd: 16rFFFFFFFFFFFFFFFF
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecAddV4I32: a with: b [
	<doNotGenerate>
	^ a i32Add: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecAddV4U32: a with: b [
	<doNotGenerate>
	^ a u32Add: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecBitAndV4U32: a with: b [
	<doNotGenerate>
	^ a bitAnd: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecBitOrV4U32: a with: b [
	<doNotGenerate>
	^ a bitOr: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecBitXorV4U32: a with: b [
	<doNotGenerate>
	^ a bitXor: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMaxV2F64: a with: b [
	<doNotGenerate>
	^ a f64Max: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMaxV4I32: a with: b [
	<doNotGenerate>
	^ a i32Max: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMaxV4U32: a with: b [
	<doNotGenerate>
	^ a u32Max: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMinV2F64: a with: b [
	<doNotGenerate>
	^ a f64Min: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMinV4I32: a with: b [
	<doNotGenerate>
	^ a i32Min: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMinV4U32: a with: b [
	<doNotGenerate>
	^ a u32Min: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMulV4I32: a with: b [
	<doNotGenerate>
	^ a i32Mul: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecMulV4U32: a with: b [
	<doNotGenerate>
	^ a u32Mul: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecNeqV4U32: a with: b [
	<doNotGenerate>
	^ a u32NeqMask: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecShlV4U32: a by: count [
	<doNotGenerate>
	^ a u32Shl: count
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecShrV4U32: a by: count [
	<doNotGenerate>
	^ a u32Shr: count
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecSubV2F64: a with: b [
	<doNotGenerate>
	^ a f64Sub: b
]

{ #category : 'simulation - intrinsics' }
LLVMIRSimdPrimitives >> vecSubV4U32: a with: b [
	<doNotGenerate>
	^ a u32Sub: b
]

{ #category : 'kernels - bitblt' }
LLVMIRSimdPrimitives >> bitbltFillU32: dst pitch: dstPitch fill: fillWord width: w height: h [
	<llvmirSimdKernel: 'llvmir_simd_bitblt_fill_u32'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #dst type: 'uint32_t *'>
	<var: #dstPitch type: 'int64_t'>
	<var: #fillWord type: 'uint32_t'>
	<var: #w type: 'int64_t'>
	<var: #h type: 'int64_t'>
	| row x rowOff vFill |
	<var: #row type: 'int64_t'>
	<var: #x type: 'int64_t'>
	<var: #rowOff type: 'int64_t'>
	<var: #vFill type: 'v4u32'>
	(w <= 0 or: [ h <= 0 ]) ifTrue: [ ^ self ].
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		vFill := self splatV4U32: fillWord.
		row := 0.
		[ row < h ] whileTrue: [
			rowOff := row * dstPitch.
			x := 0.
			[ x + 16 <= w ] whileTrue: [
				self storeV4U32: dst + rowOff + x value: vFill.
				self storeV4U32: dst + rowOff + x + 4 value: vFill.
				self storeV4U32: dst + rowOff + x + 8 value: vFill.
				self storeV4U32: dst + rowOff + x + 12 value: vFill.
				x := x + 16 ].
			[ x + 4 <= w ] whileTrue: [
				self storeV4U32: dst + rowOff + x value: vFill.
				x := x + 4 ].
			[ x < w ] whileTrue: [
				dst at: rowOff + x put: fillWord.
				x := x + 1 ].
			row := row + 1 ].
		^ self ].
	row := 0.
	[ row < h ] whileTrue: [
		rowOff := row * dstPitch.
		x := 0.
		[ x < w ] whileTrue: [
			dst at: rowOff + x put: fillWord.
			x := x + 1 ].
		row := row + 1 ]
]

{ #category : 'kernels - bitblt' }
LLVMIRSimdPrimitives >> bitbltCopyU32: dst dstPitch: dstPitch src: src srcPitch: srcPitch width: w height: h vDir: vDir hDir: hDir [
	<llvmirSimdKernel: 'llvmir_simd_bitblt_copy_u32'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #dst type: 'uint32_t *'>
	<var: #dstPitch type: 'int64_t'>
	<var: #src type: 'const uint32_t *'>
	<var: #srcPitch type: 'int64_t'>
	<var: #w type: 'int64_t'>
	<var: #h type: 'int64_t'>
	<var: #vDir type: 'int32_t'>
	<var: #hDir type: 'int32_t'>
	| row x dstOff srcOff dstStep srcStep v0 v1 v2 v3 |
	<var: #row type: 'int64_t'>
	<var: #x type: 'int64_t'>
	<var: #dstOff type: 'int64_t'>
	<var: #srcOff type: 'int64_t'>
	<var: #dstStep type: 'int64_t'>
	<var: #srcStep type: 'int64_t'>
	<var: #v0 type: 'v4u32'>
	<var: #v1 type: 'v4u32'>
	<var: #v2 type: 'v4u32'>
	<var: #v3 type: 'v4u32'>
	(w <= 0 or: [ h <= 0 ]) ifTrue: [ ^ self ].
	vDir < 0
		ifTrue: [
			dstOff := (h - 1) * dstPitch.
			srcOff := (h - 1) * srcPitch.
			dstStep := 0 - dstPitch.
			srcStep := 0 - srcPitch ]
		ifFalse: [
			dstOff := 0.
			srcOff := 0.
			dstStep := dstPitch.
			srcStep := srcPitch ].
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		row := 0.
		[ row < h ] whileTrue: [
			hDir < 0
				ifTrue: [
					x := w.
					[ x >= 4 ] whileTrue: [
						x := x - 4.
						v0 := self loadV4U32: src + srcOff + x.
						self storeV4U32: dst + dstOff + x value: v0 ].
					[ x > 0 ] whileTrue: [
						x := x - 1.
						dst at: dstOff + x put: (src at: srcOff + x) ] ]
				ifFalse: [
					x := 0.
					[ x + 16 <= w ] whileTrue: [
						v0 := self loadV4U32: src + srcOff + x.
						v1 := self loadV4U32: src + srcOff + x + 4.
						v2 := self loadV4U32: src + srcOff + x + 8.
						v3 := self loadV4U32: src + srcOff + x + 12.
						self storeV4U32: dst + dstOff + x value: v0.
						self storeV4U32: dst + dstOff + x + 4 value: v1.
						self storeV4U32: dst + dstOff + x + 8 value: v2.
						self storeV4U32: dst + dstOff + x + 12 value: v3.
						x := x + 16 ].
					[ x + 4 <= w ] whileTrue: [
						v0 := self loadV4U32: src + srcOff + x.
						self storeV4U32: dst + dstOff + x value: v0.
						x := x + 4 ].
					[ x < w ] whileTrue: [
						dst at: dstOff + x put: (src at: srcOff + x).
						x := x + 1 ] ].
			dstOff := dstOff + dstStep.
			srcOff := srcOff + srcStep.
			row := row + 1 ].
		^ self ].
	row := 0.
	[ row < h ] whileTrue: [
		hDir < 0
			ifTrue: [
				x := w.
				[ x > 0 ] whileTrue: [
					x := x - 1.
					dst at: dstOff + x put: (src at: srcOff + x) ] ]
			ifFalse: [
				x := 0.
				[ x < w ] whileTrue: [
					dst at: dstOff + x put: (src at: srcOff + x).
					x := x + 1 ] ].
		dstOff := dstOff + dstStep.
		srcOff := srcOff + srcStep.
		row := row + 1 ]
]

{ #category : 'kernels - bitblt' }
LLVMIRSimdPrimitives >> bitbltBlend34U32: dst dstPitch: dstPitch src: src srcPitch: srcPitch width: w height: h [
	<llvmirSimdKernel: 'llvmir_simd_bitblt_blend34_u32'>
	<simd: #v4u32>
	<llvmIntrinsic: #reduceOr>
	<returnTypeC: 'void'>
	<var: #dst type: 'uint32_t *'>
	<var: #dstPitch type: 'int64_t'>
	<var: #src type: 'const uint32_t *'>
	<var: #srcPitch type: 'int64_t'>
	<var: #w type: 'int64_t'>
	<var: #h type: 'int64_t'>
	| row x dstOff srcOff mZero mOne mAllOnes mRB mCarry mFF mOpaque vs vAMask vd vAlpha vUnA vZMask vNZMask vRB vAG vBlend sw dw sAlpha unA rb ag |
	<var: #row type: 'int64_t'>
	<var: #x type: 'int64_t'>
	<var: #dstOff type: 'int64_t'>
	<var: #srcOff type: 'int64_t'>
	<var: #mZero type: 'v4u32'>
	<var: #mOne type: 'v4u32'>
	<var: #mAllOnes type: 'v4u32'>
	<var: #mRB type: 'v4u32'>
	<var: #mCarry type: 'v4u32'>
	<var: #mFF type: 'v4u32'>
	<var: #mOpaque type: 'v4u32'>
	<var: #vs type: 'v4u32'>
	<var: #vAMask type: 'v4u32'>
	<var: #vd type: 'v4u32'>
	<var: #vAlpha type: 'v4u32'>
	<var: #vUnA type: 'v4u32'>
	<var: #vZMask type: 'v4u32'>
	<var: #vNZMask type: 'v4u32'>
	<var: #vRB type: 'v4u32'>
	<var: #vAG type: 'v4u32'>
	<var: #vBlend type: 'v4u32'>
	<var: #sw type: 'uint32_t'>
	<var: #dw type: 'uint32_t'>
	<var: #sAlpha type: 'uint32_t'>
	<var: #unA type: 'uint32_t'>
	<var: #rb type: 'uint32_t'>
	<var: #ag type: 'uint32_t'>
	(w <= 0 or: [ h <= 0 ]) ifTrue: [ ^ self ].
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		mZero := self splatV4U32: (self u32Const: 0).
		mOne := self splatV4U32: (self u32Const: 1).
		mAllOnes := self splatV4U32: (self u32Const: 16rFFFFFFFF).
		mRB := self splatV4U32: (self u32Const: 16r00FF00FF).
		mCarry := self splatV4U32: (self u32Const: 16r01000100).
		mFF := self splatV4U32: (self u32Const: 16rFF).
		mOpaque := self splatV4U32: (self u32Const: 16rFF000000).
		row := 0.
		[ row < h ] whileTrue: [
			dstOff := row * dstPitch.
			srcOff := row * srcPitch.
			x := 0.
			[ x + 4 <= w ] whileTrue: [
				vs := self loadV4U32: src + srcOff + x.
				vAMask := self vecBitAndV4U32: vs with: mOpaque.
				(self anyMaskV4I32: (self vecNeqV4U32: vAMask with: mZero)) ~= 0 ifTrue: [
					(self anyMaskV4I32: (self vecNeqV4U32: vAMask with: mOpaque)) = 0
						ifTrue: [ self storeV4U32: dst + dstOff + x value: vs ]
						ifFalse: [
							vd := self loadV4U32: dst + dstOff + x.
							vAlpha := self vecShrV4U32: vs by: 24.
							vUnA := self vecSubV4U32: mFF with: vAlpha.
							vZMask := self vecSubV4U32: mZero with: (self vecShrV4U32: (self vecSubV4U32: vAlpha with: mOne) by: 31).
							vNZMask := self vecBitXorV4U32: vZMask with: mAllOnes.
							vRB := self
								       vecAddV4U32: (self
										        vecBitAndV4U32: (self
												         vecShrV4U32: (self vecMulV4U32: (self vecBitAndV4U32: vd with: mRB) with: vUnA)
												         by: 8)
										        with: mRB)
								       with: (self vecBitAndV4U32: vs with: mRB).
							vAG := self
								       vecAddV4U32: (self
										        vecBitAndV4U32: (self
												         vecShrV4U32: (self
														          vecMulV4U32: (self vecBitAndV4U32: (self vecShrV4U32: vd by: 8) with: mRB)
														          with: vUnA)
												         by: 8)
										        with: mRB)
								       with: (self vecBitAndV4U32: (self vecShrV4U32: vs by: 8) with: mRB).
							vRB := self
								       vecBitOrV4U32: (self vecBitAndV4U32: vRB with: mRB)
								       with: (self vecShrV4U32: (self vecMulV4U32: (self vecBitAndV4U32: vRB with: mCarry) with: mFF) by: 8).
							vAG := self
								       vecBitOrV4U32: (self vecShlV4U32: (self vecBitAndV4U32: vAG with: mRB) by: 8)
								       with: (self vecMulV4U32: (self vecBitAndV4U32: vAG with: mCarry) with: mFF).
							vBlend := self vecBitOrV4U32: vAG with: vRB.
							self
								storeV4U32: dst + dstOff + x
								value: (self
										 vecBitOrV4U32: (self vecBitAndV4U32: vd with: vZMask)
										 with: (self vecBitAndV4U32: vBlend with: vNZMask)) ] ].
				x := x + 4 ].
			[ x < w ] whileTrue: [
				sw := src at: srcOff + x.
				sAlpha := self lshrU32: sw by: 24.
				sAlpha ~= (self u32Const: 0) ifTrue: [
					sAlpha = (self u32Const: 16rFF)
						ifTrue: [ dst at: dstOff + x put: sw ]
						ifFalse: [
							dw := dst at: dstOff + x.
							unA := (self u32Const: 16rFF) - sAlpha.
							rb := ((self lshrU32: ((dw bitAnd: (self u32Const: 16r00FF00FF)) * unA) by: 8) bitAnd: (self u32Const: 16r00FF00FF))
								+ (sw bitAnd: (self u32Const: 16r00FF00FF)).
							ag := ((self lshrU32: (((self lshrU32: dw by: 8) bitAnd: (self u32Const: 16r00FF00FF)) * unA) by: 8) bitAnd: (self u32Const: 16r00FF00FF))
								+ ((self lshrU32: sw by: 8) bitAnd: (self u32Const: 16r00FF00FF)).
							rb := (rb bitAnd: (self u32Const: 16r00FF00FF))
								bitOr: (self lshrU32: ((rb bitAnd: (self u32Const: 16r01000100)) * (self u32Const: 16rFF)) by: 8).
							ag := (self shlU32: (ag bitAnd: (self u32Const: 16r00FF00FF)) by: 8)
								bitOr: (self u32: ((ag bitAnd: (self u32Const: 16r01000100)) * (self u32Const: 16rFF))).
							dst at: dstOff + x put: (ag bitOr: rb) ] ].
				x := x + 1 ].
			row := row + 1 ].
		^ self ].
	row := 0.
	[ row < h ] whileTrue: [
		dstOff := row * dstPitch.
		srcOff := row * srcPitch.
		x := 0.
		[ x < w ] whileTrue: [
			sw := src at: srcOff + x.
			sAlpha := self lshrU32: sw by: 24.
			sAlpha ~= (self u32Const: 0) ifTrue: [
				sAlpha = (self u32Const: 16rFF)
					ifTrue: [ dst at: dstOff + x put: sw ]
					ifFalse: [
						dw := dst at: dstOff + x.
						unA := (self u32Const: 16rFF) - sAlpha.
						rb := ((self lshrU32: ((dw bitAnd: (self u32Const: 16r00FF00FF)) * unA) by: 8) bitAnd: (self u32Const: 16r00FF00FF))
							+ (sw bitAnd: (self u32Const: 16r00FF00FF)).
						ag := ((self lshrU32: (((self lshrU32: dw by: 8) bitAnd: (self u32Const: 16r00FF00FF)) * unA) by: 8) bitAnd: (self u32Const: 16r00FF00FF))
							+ ((self lshrU32: sw by: 8) bitAnd: (self u32Const: 16r00FF00FF)).
						rb := (rb bitAnd: (self u32Const: 16r00FF00FF))
							bitOr: (self lshrU32: ((rb bitAnd: (self u32Const: 16r01000100)) * (self u32Const: 16rFF)) by: 8).
						ag := (self shlU32: (ag bitAnd: (self u32Const: 16r00FF00FF)) by: 8)
							bitOr: (self u32: ((ag bitAnd: (self u32Const: 16r01000100)) * (self u32Const: 16rFF))).
						dst at: dstOff + x put: (ag bitOr: rb) ] ].
			x := x + 1 ].
		row := row + 1 ]
]

{ #category : 'kernels - matrix2x3' }
LLVMIRSimdPrimitives >> m23TransformPoint: outXY matrix: m x: x y: y [
	<llvmirSimdKernel: 'llvmir_simd_m23_transform_point'>
	<simd: #v2f64>
	<returnTypeC: 'void'>
	<var: #outXY type: 'double *'>
	<var: #m type: 'const float *'>
	<var: #x type: 'double'>
	<var: #y type: 'double'>
	| c03 c14 c25 vm03 vm14 vm25 vRes |
	<var: #c03 declareC: 'double c03[2]'>
	<var: #c14 declareC: 'double c14[2]'>
	<var: #c25 declareC: 'double c25[2]'>
	<var: #vm03 type: 'v2f64'>
	<var: #vm14 type: 'v2f64'>
	<var: #vm25 type: 'v2f64'>
	<var: #vRes type: 'v2f64'>
	c03 := self simAllocF64: 2.
	c14 := self simAllocF64: 2.
	c25 := self simAllocF64: 2.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		c03 at: 0 put: (self f64: (m at: 0)).
		c03 at: 1 put: (self f64: (m at: 3)).
		c14 at: 0 put: (self f64: (m at: 1)).
		c14 at: 1 put: (self f64: (m at: 4)).
		c25 at: 0 put: (self f64: (m at: 2)).
		c25 at: 1 put: (self f64: (m at: 5)).
		vm03 := self loadV2F64: c03.
		vm14 := self loadV2F64: c14.
		vm25 := self loadV2F64: c25.
		vRes := self
			        vecAddV2F64: (self
					         vecAddV2F64: (self vecMulV2F64: (self splatV2F64: x) with: vm03)
					         with: (self vecMulV2F64: (self splatV2F64: y) with: vm14))
			        with: vm25.
		self storeV2F64: outXY value: vRes.
		^ self ].
	outXY at: 0 put: ((x * (self f64: (m at: 0))) + (y * (self f64: (m at: 1)))) + (self f64: (m at: 2)).
	outXY at: 1 put: ((x * (self f64: (m at: 3))) + (y * (self f64: (m at: 4)))) + (self f64: (m at: 5))
]

{ #category : 'kernels - matrix2x3' }
LLVMIRSimdPrimitives >> m23TransformRect: outMinMax4 matrix: m ox: ox oy: oy cx: cx cy: cy [
	<llvmirSimdKernel: 'llvmir_simd_m23_transform_rect'>
	<simd: #v2f64>
	<llvmIntrinsic: #shufflevector>
	<returnTypeC: 'void'>
	<var: #outMinMax4 type: 'double *'>
	<var: #m type: 'const float *'>
	<var: #ox type: 'double'>
	<var: #oy type: 'double'>
	<var: #cx type: 'double'>
	<var: #cy type: 'double'>
	| px py0 py1 vx vy0 vy1 rx0 ry0 rx1 ry1 minXVec maxXVec minYVec maxYVec m0 m1 m2 m3 m4 m5 x0 y0 minX maxX minY maxY |
	<var: #px declareC: 'double px[2]'>
	<var: #py0 declareC: 'double py0[2]'>
	<var: #py1 declareC: 'double py1[2]'>
	<var: #vx type: 'v2f64'>
	<var: #vy0 type: 'v2f64'>
	<var: #vy1 type: 'v2f64'>
	<var: #rx0 type: 'v2f64'>
	<var: #ry0 type: 'v2f64'>
	<var: #rx1 type: 'v2f64'>
	<var: #ry1 type: 'v2f64'>
	<var: #minXVec type: 'v2f64'>
	<var: #maxXVec type: 'v2f64'>
	<var: #minYVec type: 'v2f64'>
	<var: #maxYVec type: 'v2f64'>
	<var: #m0 type: 'double'>
	<var: #m1 type: 'double'>
	<var: #m2 type: 'double'>
	<var: #m3 type: 'double'>
	<var: #m4 type: 'double'>
	<var: #m5 type: 'double'>
	<var: #x0 type: 'double'>
	<var: #y0 type: 'double'>
	<var: #minX type: 'double'>
	<var: #maxX type: 'double'>
	<var: #minY type: 'double'>
	<var: #maxY type: 'double'>
	px := self simAllocF64: 2.
	py0 := self simAllocF64: 2.
	py1 := self simAllocF64: 2.
	m0 := self f64: (m at: 0).
	m1 := self f64: (m at: 1).
	m2 := self f64: (m at: 2).
	m3 := self f64: (m at: 3).
	m4 := self f64: (m at: 4).
	m5 := self f64: (m at: 5).
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		px at: 0 put: ox.
		px at: 1 put: cx.
		py0 at: 0 put: oy.
		py0 at: 1 put: cy.
		py1 at: 0 put: cy.
		py1 at: 1 put: oy.
		vx := self loadV2F64: px.
		vy0 := self loadV2F64: py0.
		vy1 := self loadV2F64: py1.
		rx0 := self
			       vecAddV2F64: (self
					        vecAddV2F64: (self vecMulV2F64: vx with: (self splatV2F64: m0))
					        with: (self vecMulV2F64: vy0 with: (self splatV2F64: m1)))
			       with: (self splatV2F64: m2).
		ry0 := self
			       vecAddV2F64: (self
					        vecAddV2F64: (self vecMulV2F64: vx with: (self splatV2F64: m3))
					        with: (self vecMulV2F64: vy0 with: (self splatV2F64: m4)))
			       with: (self splatV2F64: m5).
		rx1 := self
			       vecAddV2F64: (self
					        vecAddV2F64: (self vecMulV2F64: vx with: (self splatV2F64: m0))
					        with: (self vecMulV2F64: vy1 with: (self splatV2F64: m1)))
			       with: (self splatV2F64: m2).
		ry1 := self
			       vecAddV2F64: (self
					        vecAddV2F64: (self vecMulV2F64: vx with: (self splatV2F64: m3))
					        with: (self vecMulV2F64: vy1 with: (self splatV2F64: m4)))
			       with: (self splatV2F64: m5).
		minXVec := self vecMinV2F64: rx0 with: rx1.
		minXVec := self vecMinV2F64: minXVec with: (self shuffleV2F64: minXVec with: minXVec mask: #(1 0)).
		maxXVec := self vecMaxV2F64: rx0 with: rx1.
		maxXVec := self vecMaxV2F64: maxXVec with: (self shuffleV2F64: maxXVec with: maxXVec mask: #(1 0)).
		minYVec := self vecMinV2F64: ry0 with: ry1.
		minYVec := self vecMinV2F64: minYVec with: (self shuffleV2F64: minYVec with: minYVec mask: #(1 0)).
		maxYVec := self vecMaxV2F64: ry0 with: ry1.
		maxYVec := self vecMaxV2F64: maxYVec with: (self shuffleV2F64: maxYVec with: maxYVec mask: #(1 0)).
		outMinMax4 at: 0 put: (self extractLaneV2F64: minXVec at: 0).
		outMinMax4 at: 1 put: (self extractLaneV2F64: minYVec at: 0).
		outMinMax4 at: 2 put: (self extractLaneV2F64: maxXVec at: 0).
		outMinMax4 at: 3 put: (self extractLaneV2F64: maxYVec at: 0).
		^ self ].
	minX := ((ox * m0) + (oy * m1)) + m2.
	maxX := minX.
	minY := ((ox * m3) + (oy * m4)) + m5.
	maxY := minY.
	x0 := ((cx * m0) + (cy * m1)) + m2.
	y0 := ((cx * m3) + (cy * m4)) + m5.
	minX := minX < x0 ifTrue: [ minX ] ifFalse: [ x0 ].
	maxX := maxX < x0 ifTrue: [ x0 ] ifFalse: [ maxX ].
	minY := minY < y0 ifTrue: [ minY ] ifFalse: [ y0 ].
	maxY := maxY < y0 ifTrue: [ y0 ] ifFalse: [ maxY ].
	x0 := ((cx * m0) + (oy * m1)) + m2.
	y0 := ((cx * m3) + (oy * m4)) + m5.
	minX := minX < x0 ifTrue: [ minX ] ifFalse: [ x0 ].
	maxX := maxX < x0 ifTrue: [ x0 ] ifFalse: [ maxX ].
	minY := minY < y0 ifTrue: [ minY ] ifFalse: [ y0 ].
	maxY := maxY < y0 ifTrue: [ y0 ] ifFalse: [ maxY ].
	x0 := ((ox * m0) + (cy * m1)) + m2.
	y0 := ((ox * m3) + (cy * m4)) + m5.
	minX := minX < x0 ifTrue: [ minX ] ifFalse: [ x0 ].
	maxX := maxX < x0 ifTrue: [ x0 ] ifFalse: [ maxX ].
	minY := minY < y0 ifTrue: [ minY ] ifFalse: [ y0 ].
	maxY := maxY < y0 ifTrue: [ y0 ] ifFalse: [ maxY ].
	outMinMax4 at: 0 put: minX.
	outMinMax4 at: 1 put: minY.
	outMinMax4 at: 2 put: maxX.
	outMinMax4 at: 3 put: maxY
]

{ #category : 'kernels - matrix2x3' }
LLVMIRSimdPrimitives >> m23Compose: dst m1: m1 m2: m2 [
	<llvmirSimdKernel: 'llvmir_simd_m23_compose'>
	<simd: #v2f64>
	<returnTypeC: 'void'>
	<var: #dst type: 'float *'>
	<var: #m1 type: 'const float *'>
	<var: #m2 type: 'const float *'>
	| a11 a12 a13 a21 a22 a23 b11 b12 b13 b21 b22 b23 bRow0 bRow1 vb0 vb1 vr0 vr1 |
	<var: #a11 type: 'double'>
	<var: #a12 type: 'double'>
	<var: #a13 type: 'double'>
	<var: #a21 type: 'double'>
	<var: #a22 type: 'double'>
	<var: #a23 type: 'double'>
	<var: #b11 type: 'double'>
	<var: #b12 type: 'double'>
	<var: #b13 type: 'double'>
	<var: #b21 type: 'double'>
	<var: #b22 type: 'double'>
	<var: #b23 type: 'double'>
	<var: #bRow0 declareC: 'double bRow0[2]'>
	<var: #bRow1 declareC: 'double bRow1[2]'>
	<var: #vb0 type: 'v2f64'>
	<var: #vb1 type: 'v2f64'>
	<var: #vr0 type: 'v2f64'>
	<var: #vr1 type: 'v2f64'>
	bRow0 := self simAllocF64: 2.
	bRow1 := self simAllocF64: 2.
	a11 := self f64: (m1 at: 0).
	a12 := self f64: (m1 at: 1).
	a13 := self f64: (m1 at: 2).
	a21 := self f64: (m1 at: 3).
	a22 := self f64: (m1 at: 4).
	a23 := self f64: (m1 at: 5).
	b11 := self f64: (m2 at: 0).
	b12 := self f64: (m2 at: 1).
	b13 := self f64: (m2 at: 2).
	b21 := self f64: (m2 at: 3).
	b22 := self f64: (m2 at: 4).
	b23 := self f64: (m2 at: 5).
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		bRow0 at: 0 put: b11.
		bRow0 at: 1 put: b12.
		bRow1 at: 0 put: b21.
		bRow1 at: 1 put: b22.
		vb0 := self loadV2F64: bRow0.
		vb1 := self loadV2F64: bRow1.
		vr0 := self
			       vecAddV2F64: (self vecMulV2F64: (self splatV2F64: a11) with: vb0)
			       with: (self vecMulV2F64: (self splatV2F64: a12) with: vb1).
		vr1 := self
			       vecAddV2F64: (self vecMulV2F64: (self splatV2F64: a21) with: vb0)
			       with: (self vecMulV2F64: (self splatV2F64: a22) with: vb1).
		dst at: 0 put: (self f32: (self extractLaneV2F64: vr0 at: 0)).
		dst at: 1 put: (self f32: (self extractLaneV2F64: vr0 at: 1)).
		dst at: 2 put: (self f32: ((a13 + (a11 * b13)) + (a12 * b23))).
		dst at: 3 put: (self f32: (self extractLaneV2F64: vr1 at: 0)).
		dst at: 4 put: (self f32: (self extractLaneV2F64: vr1 at: 1)).
		dst at: 5 put: (self f32: ((a23 + (a21 * b13)) + (a22 * b23))).
		^ self ].
	dst at: 0 put: (self f32: ((a11 * b11) + (a12 * b21))).
	dst at: 1 put: (self f32: ((a11 * b12) + (a12 * b22))).
	dst at: 2 put: (self f32: ((a13 + (a11 * b13)) + (a12 * b23))).
	dst at: 3 put: (self f32: ((a21 * b11) + (a22 * b21))).
	dst at: 4 put: (self f32: ((a21 * b12) + (a22 * b22))).
	dst at: 5 put: (self f32: ((a23 + (a21 * b13)) + (a22 * b23)))
]

{ #category : 'kernels - largeintegers' }
LLVMIRSimdPrimitives >> liCmpU32: a with: b length: n [
	<llvmirSimdKernel: 'llvmir_simd_li_cmp_u32'>
	<simd: #v4u32>
	<llvmIntrinsic: #reduceOr>
	<returnTypeC: 'int32_t'>
	<var: #a type: 'const uint32_t *'>
	<var: #b type: 'const uint32_t *'>
	<var: #n type: 'int64_t'>
	| i k va vb da db |
	<var: #i type: 'int64_t'>
	<var: #k type: 'int64_t'>
	<var: #va type: 'v4u32'>
	<var: #vb type: 'v4u32'>
	<var: #da type: 'uint32_t'>
	<var: #db type: 'uint32_t'>
	i := n.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i >= 4 ] whileTrue: [
			va := self loadV4U32: a + (i - 4).
			vb := self loadV4U32: b + (i - 4).
			(self unlikely: (self anyMaskV4I32: (self vecNeqV4U32: va with: vb))) ifTrue: [
				k := i - 1.
				[ k >= (i - 4) ] whileTrue: [
					da := a at: k.
					db := b at: k.
					da ~= db ifTrue: [ ^ da > db ifTrue: [ 1 ] ifFalse: [ -1 ] ].
					k := k - 1 ] ].
			i := i - 4 ] ].
	[ i > 0 ] whileTrue: [
		i := i - 1.
		da := a at: i.
		db := b at: i.
		da ~= db ifTrue: [ ^ da > db ifTrue: [ 1 ] ifFalse: [ -1 ] ] ].
	^ 0
]

{ #category : 'kernels - largeintegers' }
LLVMIRSimdPrimitives >> liAddU32: out short: shortP shortLen: shortLen long: longP longLen: longLen [
	<llvmirSimdKernel: 'llvmir_simd_li_add_u32'>
	<returnTypeC: 'uint32_t'>
	<var: #out type: 'uint32_t *'>
	<var: #shortP type: 'const uint32_t *'>
	<var: #shortLen type: 'int64_t'>
	<var: #longP type: 'const uint32_t *'>
	<var: #longLen type: 'int64_t'>
	| i accum |
	<var: #i type: 'int64_t'>
	<var: #accum type: 'uint64_t'>
	accum := self u64Const: 0.
	i := 0.
	[ i + 4 <= shortLen ] whileTrue: [
		accum := ((self lshr: accum by: 32) + (self u64: (shortP at: i))) + (self u64: (longP at: i)).
		out at: i put: (self u32: accum).
		accum := ((self lshr: accum by: 32) + (self u64: (shortP at: i + 1))) + (self u64: (longP at: i + 1)).
		out at: i + 1 put: (self u32: accum).
		accum := ((self lshr: accum by: 32) + (self u64: (shortP at: i + 2))) + (self u64: (longP at: i + 2)).
		out at: i + 2 put: (self u32: accum).
		accum := ((self lshr: accum by: 32) + (self u64: (shortP at: i + 3))) + (self u64: (longP at: i + 3)).
		out at: i + 3 put: (self u32: accum).
		i := i + 4 ].
	[ i < shortLen ] whileTrue: [
		accum := ((self lshr: accum by: 32) + (self u64: (shortP at: i))) + (self u64: (longP at: i)).
		out at: i put: (self u32: accum).
		i := i + 1 ].
	[ i < longLen ] whileTrue: [
		accum := (self lshr: accum by: 32) + (self u64: (longP at: i)).
		out at: i put: (self u32: accum).
		i := i + 1 ].
	^ self u32: (self lshr: accum by: 32)
]

{ #category : 'kernels - largeintegers' }
LLVMIRSimdPrimitives >> liSubU32: out small: smallP smallLen: smallLen large: largeP largeLen: largeLen [
	<llvmirSimdKernel: 'llvmir_simd_li_sub_u32'>
	<returnTypeC: 'uint32_t'>
	<var: #out type: 'uint32_t *'>
	<var: #smallP type: 'const uint32_t *'>
	<var: #smallLen type: 'int64_t'>
	<var: #largeP type: 'const uint32_t *'>
	<var: #largeLen type: 'int64_t'>
	| i borrow diff |
	<var: #i type: 'int64_t'>
	<var: #borrow type: 'uint64_t'>
	<var: #diff type: 'uint64_t'>
	borrow := self u64Const: 0.
	i := 0.
	[ i + 4 <= smallLen ] whileTrue: [
		diff := self subU64: (self subU64: (self u64: (largeP at: i)) by: (self u64: (smallP at: i))) by: borrow.
		out at: i put: (self u32: diff).
		borrow := (self lshr: diff by: 63) bitAnd: (self u64Const: 1).
		diff := self subU64: (self subU64: (self u64: (largeP at: i + 1)) by: (self u64: (smallP at: i + 1))) by: borrow.
		out at: i + 1 put: (self u32: diff).
		borrow := (self lshr: diff by: 63) bitAnd: (self u64Const: 1).
		diff := self subU64: (self subU64: (self u64: (largeP at: i + 2)) by: (self u64: (smallP at: i + 2))) by: borrow.
		out at: i + 2 put: (self u32: diff).
		borrow := (self lshr: diff by: 63) bitAnd: (self u64Const: 1).
		diff := self subU64: (self subU64: (self u64: (largeP at: i + 3)) by: (self u64: (smallP at: i + 3))) by: borrow.
		out at: i + 3 put: (self u32: diff).
		borrow := (self lshr: diff by: 63) bitAnd: (self u64Const: 1).
		i := i + 4 ].
	[ i < smallLen ] whileTrue: [
		diff := self subU64: (self subU64: (self u64: (largeP at: i)) by: (self u64: (smallP at: i))) by: borrow.
		out at: i put: (self u32: diff).
		borrow := (self lshr: diff by: 63) bitAnd: (self u64Const: 1).
		i := i + 1 ].
	[ i < largeLen ] whileTrue: [
		diff := self subU64: (self u64: (largeP at: i)) by: borrow.
		out at: i put: (self u32: diff).
		borrow := (self lshr: diff by: 63) bitAnd: (self u64Const: 1).
		i := i + 1 ].
	^ self u32: borrow
]

{ #category : 'kernels - largeintegers' }
LLVMIRSimdPrimitives >> liMulU32: out short: shortP shortLen: shortLen long: longP longLen: longLen [
	<llvmirSimdKernel: 'llvmir_simd_li_mul_u32'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #out type: 'uint32_t *'>
	<var: #shortP type: 'const uint32_t *'>
	<var: #shortLen type: 'int64_t'>
	<var: #longP type: 'const uint32_t *'>
	<var: #longLen type: 'int64_t'>
	| totalLen i j vz sd carry prod |
	<var: #totalLen type: 'int64_t'>
	<var: #i type: 'int64_t'>
	<var: #j type: 'int64_t'>
	<var: #vz type: 'v4u32'>
	<var: #sd type: 'uint64_t'>
	<var: #carry type: 'uint64_t'>
	<var: #prod type: 'uint64_t'>
	totalLen := shortLen + longLen.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		vz := self splatV4U32: (self u32Const: 0).
		[ i + 4 <= totalLen ] whileTrue: [
			self storeV4U32: out + i value: vz.
			i := i + 4 ] ].
	[ i < totalLen ] whileTrue: [
		out at: i put: (self u32Const: 0).
		i := i + 1 ].
	i := 0.
	[ i < shortLen ] whileTrue: [
		sd := self u64: (shortP at: i).
		sd ~= (self u64Const: 0) ifTrue: [
			carry := self u64Const: 0.
			j := 0.
			[ j + 4 <= longLen ] whileTrue: [
				prod := ((sd * (self u64: (longP at: j))) + (self u64: (out at: i + j))) + carry.
				out at: i + j put: (self u32: prod).
				carry := self lshr: prod by: 32.
				prod := ((sd * (self u64: (longP at: j + 1))) + (self u64: (out at: i + j + 1))) + carry.
				out at: i + j + 1 put: (self u32: prod).
				carry := self lshr: prod by: 32.
				prod := ((sd * (self u64: (longP at: j + 2))) + (self u64: (out at: i + j + 2))) + carry.
				out at: i + j + 2 put: (self u32: prod).
				carry := self lshr: prod by: 32.
				prod := ((sd * (self u64: (longP at: j + 3))) + (self u64: (out at: i + j + 3))) + carry.
				out at: i + j + 3 put: (self u32: prod).
				carry := self lshr: prod by: 32.
				j := j + 4 ].
			[ j < longLen ] whileTrue: [
				prod := ((sd * (self u64: (longP at: j))) + (self u64: (out at: i + j))) + carry.
				out at: i + j put: (self u32: prod).
				carry := self lshr: prod by: 32.
				j := j + 1 ].
			out at: i + longLen put: (self u32: carry) ].
		i := i + 1 ]
]

{ #category : 'kernels - largeintegers' }
LLVMIRSimdPrimitives >> liBitAndU32: out short: shortP shortLen: shortLen long: longP [
	<llvmirSimdKernel: 'llvmir_simd_li_bitand_u32'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #out type: 'uint32_t *'>
	<var: #shortP type: 'const uint32_t *'>
	<var: #shortLen type: 'int64_t'>
	<var: #longP type: 'const uint32_t *'>
	| i v0 v1 |
	<var: #i type: 'int64_t'>
	<var: #v0 type: 'v4u32'>
	<var: #v1 type: 'v4u32'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 8 <= shortLen ] whileTrue: [
			v0 := self vecBitAndV4U32: (self loadV4U32: shortP + i) with: (self loadV4U32: longP + i).
			v1 := self vecBitAndV4U32: (self loadV4U32: shortP + i + 4) with: (self loadV4U32: longP + i + 4).
			self storeV4U32: out + i value: v0.
			self storeV4U32: out + i + 4 value: v1.
			i := i + 8 ].
		[ i + 4 <= shortLen ] whileTrue: [
			v0 := self vecBitAndV4U32: (self loadV4U32: shortP + i) with: (self loadV4U32: longP + i).
			self storeV4U32: out + i value: v0.
			i := i + 4 ] ].
	[ i < shortLen ] whileTrue: [
		out at: i put: ((shortP at: i) bitAnd: (longP at: i)).
		i := i + 1 ]
]

{ #category : 'kernels - largeintegers' }
LLVMIRSimdPrimitives >> liBitOrU32: out short: shortP shortLen: shortLen long: longP longLen: longLen [
	<llvmirSimdKernel: 'llvmir_simd_li_bitor_u32'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #out type: 'uint32_t *'>
	<var: #shortP type: 'const uint32_t *'>
	<var: #shortLen type: 'int64_t'>
	<var: #longP type: 'const uint32_t *'>
	<var: #longLen type: 'int64_t'>
	| i v0 v1 |
	<var: #i type: 'int64_t'>
	<var: #v0 type: 'v4u32'>
	<var: #v1 type: 'v4u32'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 8 <= shortLen ] whileTrue: [
			v0 := self vecBitOrV4U32: (self loadV4U32: shortP + i) with: (self loadV4U32: longP + i).
			v1 := self vecBitOrV4U32: (self loadV4U32: shortP + i + 4) with: (self loadV4U32: longP + i + 4).
			self storeV4U32: out + i value: v0.
			self storeV4U32: out + i + 4 value: v1.
			i := i + 8 ].
		[ i + 4 <= shortLen ] whileTrue: [
			v0 := self vecBitOrV4U32: (self loadV4U32: shortP + i) with: (self loadV4U32: longP + i).
			self storeV4U32: out + i value: v0.
			i := i + 4 ] ].
	[ i < shortLen ] whileTrue: [
		out at: i put: ((shortP at: i) bitOr: (longP at: i)).
		i := i + 1 ].
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 4 <= longLen ] whileTrue: [
			v0 := self loadV4U32: longP + i.
			self storeV4U32: out + i value: v0.
			i := i + 4 ] ].
	[ i < longLen ] whileTrue: [
		out at: i put: (longP at: i).
		i := i + 1 ]
]

{ #category : 'kernels - largeintegers' }
LLVMIRSimdPrimitives >> liBitXorU32: out short: shortP shortLen: shortLen long: longP longLen: longLen [
	<llvmirSimdKernel: 'llvmir_simd_li_bitxor_u32'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #out type: 'uint32_t *'>
	<var: #shortP type: 'const uint32_t *'>
	<var: #shortLen type: 'int64_t'>
	<var: #longP type: 'const uint32_t *'>
	<var: #longLen type: 'int64_t'>
	| i v0 v1 |
	<var: #i type: 'int64_t'>
	<var: #v0 type: 'v4u32'>
	<var: #v1 type: 'v4u32'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 8 <= shortLen ] whileTrue: [
			v0 := self vecBitXorV4U32: (self loadV4U32: shortP + i) with: (self loadV4U32: longP + i).
			v1 := self vecBitXorV4U32: (self loadV4U32: shortP + i + 4) with: (self loadV4U32: longP + i + 4).
			self storeV4U32: out + i value: v0.
			self storeV4U32: out + i + 4 value: v1.
			i := i + 8 ].
		[ i + 4 <= shortLen ] whileTrue: [
			v0 := self vecBitXorV4U32: (self loadV4U32: shortP + i) with: (self loadV4U32: longP + i).
			self storeV4U32: out + i value: v0.
			i := i + 4 ] ].
	[ i < shortLen ] whileTrue: [
		out at: i put: (self bitXorU32: (shortP at: i) with: (longP at: i)).
		i := i + 1 ].
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 4 <= longLen ] whileTrue: [
			v0 := self loadV4U32: longP + i.
			self storeV4U32: out + i value: v0.
			i := i + 4 ] ].
	[ i < longLen ] whileTrue: [
		out at: i put: (longP at: i).
		i := i + 1 ]
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> u32Sum: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_u32_sum'>
	<simd: #v4u32>
	<returnTypeC: 'int64_t'>
	<var: #a type: 'const uint32_t *'>
	<var: #n type: 'int64_t'>
	| i lim total accLo accHi mLo v loSum hiSum |
	<var: #i type: 'int64_t'>
	<var: #lim type: 'int64_t'>
	<var: #total type: 'int64_t'>
	<var: #accLo type: 'v4u32'>
	<var: #accHi type: 'v4u32'>
	<var: #mLo type: 'v4u32'>
	<var: #v type: 'v4u32'>
	<var: #loSum type: 'int64_t'>
	<var: #hiSum type: 'int64_t'>
	total := 0.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		mLo := self splatV4U32: (self u32Const: 16rFFFF).
		[ i + 4 <= n ] whileTrue: [
			lim := i + 4096.
			lim > n ifTrue: [ lim := n ].
			accLo := self splatV4U32: (self u32Const: 0).
			accHi := self splatV4U32: (self u32Const: 0).
			[ i + 4 <= lim ] whileTrue: [
				v := self loadV4U32: a + i.
				accLo := self vecAddV4U32: accLo with: (self vecBitAndV4U32: v with: mLo).
				accHi := self vecAddV4U32: accHi with: (self vecShrV4U32: v by: 16).
				i := i + 4 ].
			loSum := (((self i64: (self extractLaneV4U32: accLo at: 0))
				+ (self i64: (self extractLaneV4U32: accLo at: 1)))
				+ (self i64: (self extractLaneV4U32: accLo at: 2)))
				+ (self i64: (self extractLaneV4U32: accLo at: 3)).
			hiSum := (((self i64: (self extractLaneV4U32: accHi at: 0))
				+ (self i64: (self extractLaneV4U32: accHi at: 1)))
				+ (self i64: (self extractLaneV4U32: accHi at: 2)))
				+ (self i64: (self extractLaneV4U32: accHi at: 3)).
			total := total + loSum + (hiSum * 65536) ] ].
	[ i < n ] whileTrue: [
		total := total + (self i64: (a at: i)).
		i := i + 1 ].
	^ total
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> u32Min: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_u32_min'>
	<simd: #v4u32>
	<returnTypeC: 'uint32_t'>
	<var: #a type: 'const uint32_t *'>
	<var: #n type: 'int64_t'>
	| i best vBest v lane |
	<var: #i type: 'int64_t'>
	<var: #best type: 'uint32_t'>
	<var: #vBest type: 'v4u32'>
	<var: #v type: 'v4u32'>
	<var: #lane type: 'uint32_t'>
	n <= 0 ifTrue: [ ^ self u32Const: 0 ].
	best := a at: 0.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		n >= 4 ifTrue: [
			vBest := self loadV4U32: a.
			i := 4.
			[ i + 4 <= n ] whileTrue: [
				v := self loadV4U32: a + i.
				vBest := self vecMinV4U32: vBest with: v.
				i := i + 4 ].
			best := self extractLaneV4U32: vBest at: 0.
			lane := self extractLaneV4U32: vBest at: 1.
			lane < best ifTrue: [ best := lane ].
			lane := self extractLaneV4U32: vBest at: 2.
			lane < best ifTrue: [ best := lane ].
			lane := self extractLaneV4U32: vBest at: 3.
			lane < best ifTrue: [ best := lane ] ] ].
	[ i < n ] whileTrue: [
		lane := a at: i.
		lane < best ifTrue: [ best := lane ].
		i := i + 1 ].
	^ best
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> u32Max: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_u32_max'>
	<simd: #v4u32>
	<returnTypeC: 'uint32_t'>
	<var: #a type: 'const uint32_t *'>
	<var: #n type: 'int64_t'>
	| i best vBest v lane |
	<var: #i type: 'int64_t'>
	<var: #best type: 'uint32_t'>
	<var: #vBest type: 'v4u32'>
	<var: #v type: 'v4u32'>
	<var: #lane type: 'uint32_t'>
	n <= 0 ifTrue: [ ^ self u32Const: 0 ].
	best := a at: 0.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		n >= 4 ifTrue: [
			vBest := self loadV4U32: a.
			i := 4.
			[ i + 4 <= n ] whileTrue: [
				v := self loadV4U32: a + i.
				vBest := self vecMaxV4U32: vBest with: v.
				i := i + 4 ].
			best := self extractLaneV4U32: vBest at: 0.
			lane := self extractLaneV4U32: vBest at: 1.
			lane > best ifTrue: [ best := lane ].
			lane := self extractLaneV4U32: vBest at: 2.
			lane > best ifTrue: [ best := lane ].
			lane := self extractLaneV4U32: vBest at: 3.
			lane > best ifTrue: [ best := lane ] ] ].
	[ i < n ] whileTrue: [
		lane := a at: i.
		lane > best ifTrue: [ best := lane ].
		i := i + 1 ].
	^ best
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> u32Axpy: y x: x alpha: alpha length: n [
	<llvmirSimdKernel: 'llvmir_simd_u32_axpy'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #y type: 'uint32_t *'>
	<var: #x type: 'const uint32_t *'>
	<var: #alpha type: 'uint32_t'>
	<var: #n type: 'int64_t'>
	| i vAlpha vx vy |
	<var: #i type: 'int64_t'>
	<var: #vAlpha type: 'v4u32'>
	<var: #vx type: 'v4u32'>
	<var: #vy type: 'v4u32'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		vAlpha := self splatV4U32: alpha.
		[ i + 4 <= n ] whileTrue: [
			vx := self loadV4U32: x + i.
			vy := self loadV4U32: y + i.
			self storeV4U32: y + i value: (self vecAddV4U32: (self vecMulV4U32: vx with: vAlpha) with: vy).
			i := i + 4 ] ].
	[ i < n ] whileTrue: [
		y at: i put: (self u32: (alpha * (x at: i)) + (y at: i)).
		i := i + 1 ]
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> u32BitAnd: dst with: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_u32_bitand'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #dst type: 'uint32_t *'>
	<var: #src type: 'const uint32_t *'>
	<var: #n type: 'int64_t'>
	| i v |
	<var: #i type: 'int64_t'>
	<var: #v type: 'v4u32'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 4 <= n ] whileTrue: [
			v := self vecBitAndV4U32: (self loadV4U32: dst + i) with: (self loadV4U32: src + i).
			self storeV4U32: dst + i value: v.
			i := i + 4 ] ].
	[ i < n ] whileTrue: [
		dst at: i put: ((dst at: i) bitAnd: (src at: i)).
		i := i + 1 ]
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> u32BitOr: dst with: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_u32_bitor'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #dst type: 'uint32_t *'>
	<var: #src type: 'const uint32_t *'>
	<var: #n type: 'int64_t'>
	| i v |
	<var: #i type: 'int64_t'>
	<var: #v type: 'v4u32'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 4 <= n ] whileTrue: [
			v := self vecBitOrV4U32: (self loadV4U32: dst + i) with: (self loadV4U32: src + i).
			self storeV4U32: dst + i value: v.
			i := i + 4 ] ].
	[ i < n ] whileTrue: [
		dst at: i put: ((dst at: i) bitOr: (src at: i)).
		i := i + 1 ]
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> u32BitXor: dst with: src length: n [
	<llvmirSimdKernel: 'llvmir_simd_u32_bitxor'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #dst type: 'uint32_t *'>
	<var: #src type: 'const uint32_t *'>
	<var: #n type: 'int64_t'>
	| i v |
	<var: #i type: 'int64_t'>
	<var: #v type: 'v4u32'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		[ i + 4 <= n ] whileTrue: [
			v := self vecBitXorV4U32: (self loadV4U32: dst + i) with: (self loadV4U32: src + i).
			self storeV4U32: dst + i value: v.
			i := i + 4 ] ].
	[ i < n ] whileTrue: [
		dst at: i put: (self bitXorU32: (dst at: i) with: (src at: i)).
		i := i + 1 ]
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> u32Ctpop: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_u32_ctpop'>
	<simd: #v4u32>
	<returnTypeC: 'int64_t'>
	<var: #a type: 'const uint32_t *'>
	<var: #n type: 'int64_t'>
	| i lim total m55 m33 m0F mFF mFFFF acc v w |
	<var: #i type: 'int64_t'>
	<var: #lim type: 'int64_t'>
	<var: #total type: 'int64_t'>
	<var: #m55 type: 'v4u32'>
	<var: #m33 type: 'v4u32'>
	<var: #m0F type: 'v4u32'>
	<var: #mFF type: 'v4u32'>
	<var: #mFFFF type: 'v4u32'>
	<var: #acc type: 'v4u32'>
	<var: #v type: 'v4u32'>
	<var: #w type: 'uint32_t'>
	total := 0.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		m55 := self splatV4U32: (self u32Const: 16r55555555).
		m33 := self splatV4U32: (self u32Const: 16r33333333).
		m0F := self splatV4U32: (self u32Const: 16r0F0F0F0F).
		mFF := self splatV4U32: (self u32Const: 16r00FF00FF).
		mFFFF := self splatV4U32: (self u32Const: 16r0000FFFF).
		[ i + 4 <= n ] whileTrue: [
			lim := i + 120.
			lim > n ifTrue: [ lim := n ].
			acc := self splatV4U32: (self u32Const: 0).
			[ i + 4 <= lim ] whileTrue: [
				v := self loadV4U32: a + i.
				v := self vecSubV4U32: v with: (self vecBitAndV4U32: (self vecShrV4U32: v by: 1) with: m55).
				v := self
					     vecAddV4U32: (self vecBitAndV4U32: v with: m33)
					     with: (self vecBitAndV4U32: (self vecShrV4U32: v by: 2) with: m33).
				v := self vecBitAndV4U32: (self vecAddV4U32: v with: (self vecShrV4U32: v by: 4)) with: m0F.
				acc := self vecAddV4U32: acc with: v.
				i := i + 4 ].
			acc := self
				       vecAddV4U32: (self vecBitAndV4U32: acc with: mFF)
				       with: (self vecBitAndV4U32: (self vecShrV4U32: acc by: 8) with: mFF).
			acc := self
				       vecAddV4U32: (self vecBitAndV4U32: acc with: mFFFF)
				       with: (self vecShrV4U32: acc by: 16).
			total := total
				+ (self i64: (self extractLaneV4U32: acc at: 0))
				+ (self i64: (self extractLaneV4U32: acc at: 1))
				+ (self i64: (self extractLaneV4U32: acc at: 2))
				+ (self i64: (self extractLaneV4U32: acc at: 3)) ] ].
	[ i < n ] whileTrue: [
		w := a at: i.
		w := self u32: w - ((self lshrU32: w by: 1) bitAnd: (self u32Const: 16r55555555)).
		w := (w bitAnd: (self u32Const: 16r33333333)) + ((self lshrU32: w by: 2) bitAnd: (self u32Const: 16r33333333)).
		w := (w + (self lshrU32: w by: 4)) bitAnd: (self u32Const: 16r0F0F0F0F).
		w := (w bitAnd: (self u32Const: 16r00FF00FF)) + ((self lshrU32: w by: 8) bitAnd: (self u32Const: 16r00FF00FF)).
		w := (w bitAnd: (self u32Const: 16r0000FFFF)) + (self lshrU32: w by: 16).
		total := total + (self i64: w).
		i := i + 1 ].
	^ total
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> u32Hash: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_u32_hash'>
	<simd: #v4u32>
	<returnTypeC: 'uint32_t'>
	<var: #a type: 'const uint32_t *'>
	<var: #n type: 'int64_t'>
	| i seeds vAcc vMul1 vMul2 va acc0 acc1 acc2 acc3 h |
	<var: #i type: 'int64_t'>
	<var: #seeds declareC: 'uint32_t seeds[4]'>
	<var: #vAcc type: 'v4u32'>
	<var: #vMul1 type: 'v4u32'>
	<var: #vMul2 type: 'v4u32'>
	<var: #va type: 'v4u32'>
	<var: #acc0 type: 'uint32_t'>
	<var: #acc1 type: 'uint32_t'>
	<var: #acc2 type: 'uint32_t'>
	<var: #acc3 type: 'uint32_t'>
	<var: #h type: 'uint32_t'>
	seeds := self simAllocU32: 4.
	acc0 := self u32Const: 16r9E3779B1.
	acc1 := self u32Const: 16r85EBCA77.
	acc2 := self u32Const: 16rC2B2AE3D.
	acc3 := self u32Const: 16r27D4EB2F.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		seeds at: 0 put: acc0.
		seeds at: 1 put: acc1.
		seeds at: 2 put: acc2.
		seeds at: 3 put: acc3.
		vAcc := self loadV4U32: seeds.
		vMul1 := self splatV4U32: (self u32Const: 16r9E3779B1).
		vMul2 := self splatV4U32: (self u32Const: 16r85EBCA77).
		[ i + 4 <= n ] whileTrue: [
			va := self loadV4U32: a + i.
			vAcc := self vecMulV4U32: (self vecBitXorV4U32: vAcc with: (self vecMulV4U32: va with: vMul1)) with: vMul2.
			i := i + 4 ].
		acc0 := self extractLaneV4U32: vAcc at: 0.
		acc1 := self extractLaneV4U32: vAcc at: 1.
		acc2 := self extractLaneV4U32: vAcc at: 2.
		acc3 := self extractLaneV4U32: vAcc at: 3 ].
	[ i + 4 <= n ] whileTrue: [
		acc0 := self u32: (self bitXorU32: acc0 with: (self u32: (a at: i) * (self u32Const: 16r9E3779B1))) * (self u32Const: 16r85EBCA77).
		acc1 := self u32: (self bitXorU32: acc1 with: (self u32: (a at: i + 1) * (self u32Const: 16r9E3779B1))) * (self u32Const: 16r85EBCA77).
		acc2 := self u32: (self bitXorU32: acc2 with: (self u32: (a at: i + 2) * (self u32Const: 16r9E3779B1))) * (self u32Const: 16r85EBCA77).
		acc3 := self u32: (self bitXorU32: acc3 with: (self u32: (a at: i + 3) * (self u32Const: 16r9E3779B1))) * (self u32Const: 16r85EBCA77).
		i := i + 4 ].
	h := self u32: ((acc0 + ((self shlU32: acc1 by: 5) bitOr: (self lshrU32: acc1 by: 27)))
		+ (((self shlU32: acc2 by: 11) bitOr: (self lshrU32: acc2 by: 21))
			+ ((self shlU32: acc3 by: 17) bitOr: (self lshrU32: acc3 by: 15))))
		+ (self u32: n).
	[ i < n ] whileTrue: [
		h := self u32: (self bitXorU32: h with: (self u32: (a at: i) * (self u32Const: 16rC2B2AE3D))) * (self u32Const: 16r27D4EB2F).
		i := i + 1 ].
	h := self bitXorU32: h with: (self lshrU32: h by: 16).
	h := self u32: h * (self u32Const: 16r85EBCA77).
	h := self bitXorU32: h with: (self lshrU32: h by: 13).
	^ h bitAnd: (self u32Const: 16r1FFFFFFF)
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> i32Sum: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_i32_sum'>
	<simd: #v4u32>
	<returnTypeC: 'int64_t'>
	<var: #a type: 'const int32_t *'>
	<var: #n type: 'int64_t'>
	| i start lim cnt total accLo accHi mLo mSign v loSum hiSum |
	<var: #i type: 'int64_t'>
	<var: #start type: 'int64_t'>
	<var: #lim type: 'int64_t'>
	<var: #cnt type: 'int64_t'>
	<var: #total type: 'int64_t'>
	<var: #accLo type: 'v4u32'>
	<var: #accHi type: 'v4u32'>
	<var: #mLo type: 'v4u32'>
	<var: #mSign type: 'v4u32'>
	<var: #v type: 'v4u32'>
	<var: #loSum type: 'int64_t'>
	<var: #hiSum type: 'int64_t'>
	total := 0.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		mLo := self splatV4U32: (self u32Const: 16rFFFF).
		mSign := self splatV4U32: (self u32Const: 16r80000000).
		[ i + 4 <= n ] whileTrue: [
			start := i.
			lim := i + 4096.
			lim > n ifTrue: [ lim := n ].
			accLo := self splatV4U32: (self u32Const: 0).
			accHi := self splatV4U32: (self u32Const: 0).
			[ i + 4 <= lim ] whileTrue: [
				v := self vecBitXorV4U32: (self loadV4U32: a + i) with: mSign.
				accLo := self vecAddV4U32: accLo with: (self vecBitAndV4U32: v with: mLo).
				accHi := self vecAddV4U32: accHi with: (self vecShrV4U32: v by: 16).
				i := i + 4 ].
			cnt := i - start.
			loSum := (((self i64: (self extractLaneV4U32: accLo at: 0))
				+ (self i64: (self extractLaneV4U32: accLo at: 1)))
				+ (self i64: (self extractLaneV4U32: accLo at: 2)))
				+ (self i64: (self extractLaneV4U32: accLo at: 3)).
			hiSum := (((self i64: (self extractLaneV4U32: accHi at: 0))
				+ (self i64: (self extractLaneV4U32: accHi at: 1)))
				+ (self i64: (self extractLaneV4U32: accHi at: 2)))
				+ (self i64: (self extractLaneV4U32: accHi at: 3)).
			total := (total + loSum + (hiSum * 65536)) - (cnt * (self i64: (self shl: (self u64Const: 1) by: 31))) ] ].
	[ i < n ] whileTrue: [
		total := total + (self i64: (a at: i)).
		i := i + 1 ].
	^ total
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> i32Min: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_i32_min'>
	<simd: #v4i32>
	<returnTypeC: 'int32_t'>
	<var: #a type: 'const int32_t *'>
	<var: #n type: 'int64_t'>
	| i best vBest v lane |
	<var: #i type: 'int64_t'>
	<var: #best type: 'int32_t'>
	<var: #vBest type: 'v4i32'>
	<var: #v type: 'v4i32'>
	<var: #lane type: 'int32_t'>
	n <= 0 ifTrue: [ ^ 0 ].
	best := a at: 0.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		n >= 4 ifTrue: [
			vBest := self loadV4I32: a.
			i := 4.
			[ i + 4 <= n ] whileTrue: [
				v := self loadV4I32: a + i.
				vBest := self vecMinV4I32: vBest with: v.
				i := i + 4 ].
			best := self extractLaneV4I32: vBest at: 0.
			lane := self extractLaneV4I32: vBest at: 1.
			lane < best ifTrue: [ best := lane ].
			lane := self extractLaneV4I32: vBest at: 2.
			lane < best ifTrue: [ best := lane ].
			lane := self extractLaneV4I32: vBest at: 3.
			lane < best ifTrue: [ best := lane ] ] ].
	[ i < n ] whileTrue: [
		lane := a at: i.
		lane < best ifTrue: [ best := lane ].
		i := i + 1 ].
	^ best
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> i32Max: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_i32_max'>
	<simd: #v4i32>
	<returnTypeC: 'int32_t'>
	<var: #a type: 'const int32_t *'>
	<var: #n type: 'int64_t'>
	| i best vBest v lane |
	<var: #i type: 'int64_t'>
	<var: #best type: 'int32_t'>
	<var: #vBest type: 'v4i32'>
	<var: #v type: 'v4i32'>
	<var: #lane type: 'int32_t'>
	n <= 0 ifTrue: [ ^ 0 ].
	best := a at: 0.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		n >= 4 ifTrue: [
			vBest := self loadV4I32: a.
			i := 4.
			[ i + 4 <= n ] whileTrue: [
				v := self loadV4I32: a + i.
				vBest := self vecMaxV4I32: vBest with: v.
				i := i + 4 ].
			best := self extractLaneV4I32: vBest at: 0.
			lane := self extractLaneV4I32: vBest at: 1.
			lane > best ifTrue: [ best := lane ].
			lane := self extractLaneV4I32: vBest at: 2.
			lane > best ifTrue: [ best := lane ].
			lane := self extractLaneV4I32: vBest at: 3.
			lane > best ifTrue: [ best := lane ] ] ].
	[ i < n ] whileTrue: [
		lane := a at: i.
		lane > best ifTrue: [ best := lane ].
		i := i + 1 ].
	^ best
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> i32Axpy: y x: x alpha: alpha length: n [
	<llvmirSimdKernel: 'llvmir_simd_i32_axpy'>
	<simd: #v4u32>
	<returnTypeC: 'void'>
	<var: #y type: 'int32_t *'>
	<var: #x type: 'const int32_t *'>
	<var: #alpha type: 'int32_t'>
	<var: #n type: 'int64_t'>
	| i uAlpha vAlpha vx vy |
	<var: #i type: 'int64_t'>
	<var: #uAlpha type: 'uint32_t'>
	<var: #vAlpha type: 'v4u32'>
	<var: #vx type: 'v4u32'>
	<var: #vy type: 'v4u32'>
	uAlpha := self u32: alpha.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		vAlpha := self splatV4U32: uAlpha.
		[ i + 4 <= n ] whileTrue: [
			vx := self loadV4U32: x + i.
			vy := self loadV4U32: y + i.
			self
				storeV4U32: y + i
				value: (self vecAddV4U32: (self vecMulV4U32: vx with: vAlpha) with: vy).
			i := i + 4 ] ].
	[ i < n ] whileTrue: [
		y at: i put: (self i32: (self u32: (uAlpha * (self u32: (x at: i))) + (self u32: (y at: i)))).
		i := i + 1 ]
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> f64Sum: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_f64_sum'>
	<simd: #v2f64>
	<returnTypeC: 'double'>
	<var: #a type: 'const double *'>
	<var: #n type: 'int64_t'>
	| i acc0 acc1 sum acc v |
	<var: #i type: 'int64_t'>
	<var: #acc0 type: 'double'>
	<var: #acc1 type: 'double'>
	<var: #sum type: 'double'>
	<var: #acc type: 'v2f64'>
	<var: #v type: 'v2f64'>
	i := 0.
	acc0 := 0.0.
	acc1 := 0.0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		acc := self splatV2F64: 0.0.
		[ i + 2 <= n ] whileTrue: [
			v := self loadV2F64: a + i.
			acc := self vecAddV2F64: acc with: v.
			i := i + 2 ].
		acc0 := self extractLaneV2F64: acc at: 0.
		acc1 := self extractLaneV2F64: acc at: 1 ].
	[ i + 2 <= n ] whileTrue: [
		acc0 := acc0 + (a at: i).
		acc1 := acc1 + (a at: i + 1).
		i := i + 2 ].
	sum := acc0 + acc1.
	[ i < n ] whileTrue: [
		sum := sum + (a at: i).
		i := i + 1 ].
	^ sum
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> f64Min: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_f64_min'>
	<simd: #v2f64>
	<returnTypeC: 'double'>
	<var: #a type: 'const double *'>
	<var: #n type: 'int64_t'>
	| i best best0 best1 vBest v elem e0 e1 |
	<var: #i type: 'int64_t'>
	<var: #best type: 'double'>
	<var: #best0 type: 'double'>
	<var: #best1 type: 'double'>
	<var: #vBest type: 'v2f64'>
	<var: #v type: 'v2f64'>
	<var: #elem type: 'double'>
	<var: #e0 type: 'double'>
	<var: #e1 type: 'double'>
	n <= 0 ifTrue: [ ^ 0.0 ].
	n = 1 ifTrue: [ ^ a at: 0 ].
	best0 := a at: 0.
	best1 := a at: 1.
	i := 2.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		vBest := self loadV2F64: a.
		[ i + 2 <= n ] whileTrue: [
			v := self loadV2F64: a + i.
			vBest := self vecMinV2F64: vBest with: v.
			i := i + 2 ].
		best0 := self extractLaneV2F64: vBest at: 0.
		best1 := self extractLaneV2F64: vBest at: 1 ].
	[ i + 2 <= n ] whileTrue: [
		e0 := a at: i.
		e1 := a at: i + 1.
		best0 := best0 ~= best0
			         ifTrue: [ best0 ]
			         ifFalse: [ best0 < e0 ifTrue: [ best0 ] ifFalse: [ e0 ] ].
		best1 := best1 ~= best1
			         ifTrue: [ best1 ]
			         ifFalse: [ best1 < e1 ifTrue: [ best1 ] ifFalse: [ e1 ] ].
		i := i + 2 ].
	best := best0 ~= best0
		        ifTrue: [ best0 ]
		        ifFalse: [ best0 < best1 ifTrue: [ best0 ] ifFalse: [ best1 ] ].
	[ i < n ] whileTrue: [
		elem := a at: i.
		best := best ~= best
			        ifTrue: [ best ]
			        ifFalse: [ best < elem ifTrue: [ best ] ifFalse: [ elem ] ].
		i := i + 1 ].
	best = 0.0 ifTrue: [
		best := 0.0.
		i := 0.
		[ i < n ] whileTrue: [
			elem := a at: i.
			(elem = 0.0 and: [ (self signbitF64: elem) ~= 0 ]) ifTrue: [
				^ -0.0 ].
			i := i + 1 ] ].
	^ best
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> f64Max: a length: n [
	<llvmirSimdKernel: 'llvmir_simd_f64_max'>
	<simd: #v2f64>
	<returnTypeC: 'double'>
	<var: #a type: 'const double *'>
	<var: #n type: 'int64_t'>
	| i best best0 best1 vBest v elem e0 e1 |
	<var: #i type: 'int64_t'>
	<var: #best type: 'double'>
	<var: #best0 type: 'double'>
	<var: #best1 type: 'double'>
	<var: #vBest type: 'v2f64'>
	<var: #v type: 'v2f64'>
	<var: #elem type: 'double'>
	<var: #e0 type: 'double'>
	<var: #e1 type: 'double'>
	n <= 0 ifTrue: [ ^ 0.0 ].
	n = 1 ifTrue: [ ^ a at: 0 ].
	best0 := a at: 0.
	best1 := a at: 1.
	i := 2.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		vBest := self loadV2F64: a.
		[ i + 2 <= n ] whileTrue: [
			v := self loadV2F64: a + i.
			vBest := self vecMaxV2F64: vBest with: v.
			i := i + 2 ].
		best0 := self extractLaneV2F64: vBest at: 0.
		best1 := self extractLaneV2F64: vBest at: 1 ].
	[ i + 2 <= n ] whileTrue: [
		e0 := a at: i.
		e1 := a at: i + 1.
		best0 := best0 ~= best0
			         ifTrue: [ best0 ]
			         ifFalse: [ best0 > e0 ifTrue: [ best0 ] ifFalse: [ e0 ] ].
		best1 := best1 ~= best1
			         ifTrue: [ best1 ]
			         ifFalse: [ best1 > e1 ifTrue: [ best1 ] ifFalse: [ e1 ] ].
		i := i + 2 ].
	best := best0 ~= best0
		        ifTrue: [ best0 ]
		        ifFalse: [ best0 > best1 ifTrue: [ best0 ] ifFalse: [ best1 ] ].
	[ i < n ] whileTrue: [
		elem := a at: i.
		best := best ~= best
			        ifTrue: [ best ]
			        ifFalse: [ best > elem ifTrue: [ best ] ifFalse: [ elem ] ].
		i := i + 1 ].
	best = 0.0 ifTrue: [
		best := -0.0.
		i := 0.
		[ i < n ] whileTrue: [
			elem := a at: i.
			(elem = 0.0 and: [ (self signbitF64: elem) = 0 ]) ifTrue: [
				^ 0.0 ].
			i := i + 1 ] ].
	^ best
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> f64Axpy: y x: x alpha: alpha length: n [
	<llvmirSimdKernel: 'llvmir_simd_f64_axpy'>
	<simd: #v2f64>
	<returnTypeC: 'void'>
	<var: #y type: 'double *'>
	<var: #x type: 'const double *'>
	<var: #alpha type: 'double'>
	<var: #n type: 'int64_t'>
	| i vAlpha vx vy |
	<var: #i type: 'int64_t'>
	<var: #vAlpha type: 'v2f64'>
	<var: #vx type: 'v2f64'>
	<var: #vy type: 'v2f64'>
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		vAlpha := self splatV2F64: alpha.
		[ i + 2 <= n ] whileTrue: [
			vx := self loadV2F64: x + i.
			vy := self loadV2F64: y + i.
			self storeV2F64: y + i value: (self vecAddV2F64: (self vecMulV2F64: vAlpha with: vx) with: vy).
			i := i + 2 ] ].
	[ i < n ] whileTrue: [
		y at: i put: (alpha * (x at: i)) + (y at: i).
		i := i + 1 ]
]

{ #category : 'kernels - bulk' }
LLVMIRSimdPrimitives >> f64Hash: a length: nF64 [
	<llvmirSimdKernel: 'llvmir_simd_f64_hash'>
	<simd: #v4u32>
	<returnTypeC: 'uint32_t'>
	<var: #a type: 'const uint32_t *'>
	<var: #nF64 type: 'int64_t'>
	| nWords i lo0 hi0 lo1 hi1 norm seeds vAcc vMul1 vMul2 va acc0 acc1 acc2 acc3 h |
	<var: #nWords type: 'int64_t'>
	<var: #i type: 'int64_t'>
	<var: #lo0 type: 'uint32_t'>
	<var: #hi0 type: 'uint32_t'>
	<var: #lo1 type: 'uint32_t'>
	<var: #hi1 type: 'uint32_t'>
	<var: #norm declareC: 'uint32_t norm[4]'>
	<var: #seeds declareC: 'uint32_t seeds[4]'>
	<var: #vAcc type: 'v4u32'>
	<var: #vMul1 type: 'v4u32'>
	<var: #vMul2 type: 'v4u32'>
	<var: #va type: 'v4u32'>
	<var: #acc0 type: 'uint32_t'>
	<var: #acc1 type: 'uint32_t'>
	<var: #acc2 type: 'uint32_t'>
	<var: #acc3 type: 'uint32_t'>
	<var: #h type: 'uint32_t'>
	norm := self simAllocU32: 4.
	seeds := self simAllocU32: 4.
	nWords := nF64 * 2.
	acc0 := self u32Const: 16r9E3779B1.
	acc1 := self u32Const: 16r85EBCA77.
	acc2 := self u32Const: 16rC2B2AE3D.
	acc3 := self u32Const: 16r27D4EB2F.
	i := 0.
	self cppIf: #'LLVMIR_HAVE_SIMD128' ifTrue: [
		seeds at: 0 put: acc0.
		seeds at: 1 put: acc1.
		seeds at: 2 put: acc2.
		seeds at: 3 put: acc3.
		vAcc := self loadV4U32: seeds.
		vMul1 := self splatV4U32: (self u32Const: 16r9E3779B1).
		vMul2 := self splatV4U32: (self u32Const: 16r85EBCA77).
		[ i + 4 <= nWords ] whileTrue: [
			lo0 := a at: i.
			hi0 := a at: i + 1.
			(lo0 = (self u32Const: 0) and: [ hi0 = (self u32Const: 16r80000000) ]) ifTrue: [
				hi0 := self u32Const: 0 ].
			lo1 := a at: i + 2.
			hi1 := a at: i + 3.
			(lo1 = (self u32Const: 0) and: [ hi1 = (self u32Const: 16r80000000) ]) ifTrue: [
				hi1 := self u32Const: 0 ].
			norm at: 0 put: lo0.
			norm at: 1 put: hi0.
			norm at: 2 put: lo1.
			norm at: 3 put: hi1.
			va := self loadV4U32: norm.
			vAcc := self vecMulV4U32: (self vecBitXorV4U32: vAcc with: (self vecMulV4U32: va with: vMul1)) with: vMul2.
			i := i + 4 ].
		acc0 := self extractLaneV4U32: vAcc at: 0.
		acc1 := self extractLaneV4U32: vAcc at: 1.
		acc2 := self extractLaneV4U32: vAcc at: 2.
		acc3 := self extractLaneV4U32: vAcc at: 3 ].
	[ i + 4 <= nWords ] whileTrue: [
		lo0 := a at: i.
		hi0 := a at: i + 1.
		(lo0 = (self u32Const: 0) and: [ hi0 = (self u32Const: 16r80000000) ]) ifTrue: [
			hi0 := self u32Const: 0 ].
		lo1 := a at: i + 2.
		hi1 := a at: i + 3.
		(lo1 = (self u32Const: 0) and: [ hi1 = (self u32Const: 16r80000000) ]) ifTrue: [
			hi1 := self u32Const: 0 ].
		acc0 := self u32: (self bitXorU32: acc0 with: (self u32: lo0 * (self u32Const: 16r9E3779B1))) * (self u32Const: 16r85EBCA77).
		acc1 := self u32: (self bitXorU32: acc1 with: (self u32: hi0 * (self u32Const: 16r9E3779B1))) * (self u32Const: 16r85EBCA77).
		acc2 := self u32: (self bitXorU32: acc2 with: (self u32: lo1 * (self u32Const: 16r9E3779B1))) * (self u32Const: 16r85EBCA77).
		acc3 := self u32: (self bitXorU32: acc3 with: (self u32: hi1 * (self u32Const: 16r9E3779B1))) * (self u32Const: 16r85EBCA77).
		i := i + 4 ].
	h := self u32: ((acc0 + ((self shlU32: acc1 by: 5) bitOr: (self lshrU32: acc1 by: 27)))
		+ (((self shlU32: acc2 by: 11) bitOr: (self lshrU32: acc2 by: 21))
			+ ((self shlU32: acc3 by: 17) bitOr: (self lshrU32: acc3 by: 15))))
		+ (self u32: nF64).
	[ i + 2 <= nWords ] whileTrue: [
		lo0 := a at: i.
		hi0 := a at: i + 1.
		(lo0 = (self u32Const: 0) and: [ hi0 = (self u32Const: 16r80000000) ]) ifTrue: [
			hi0 := self u32Const: 0 ].
		h := self u32: (self bitXorU32: h with: (self u32: lo0 * (self u32Const: 16rC2B2AE3D))) * (self u32Const: 16r27D4EB2F).
		h := self u32: (self bitXorU32: h with: (self u32: hi0 * (self u32Const: 16rC2B2AE3D))) * (self u32Const: 16r27D4EB2F).
		i := i + 2 ].
	h := self bitXorU32: h with: (self lshrU32: h by: 16).
	h := self u32: h * (self u32Const: 16r85EBCA77).
	h := self bitXorU32: h with: (self lshrU32: h by: 13).
	^ h bitAnd: (self u32Const: 16r1FFFFFFF)
]
