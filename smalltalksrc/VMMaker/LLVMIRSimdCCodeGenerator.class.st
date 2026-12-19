"
Slang C code generator for Pharo's single-source portable SIMD primitives.

Translates LLVMIRSimdPrimitives (real executable Smalltalk methods in a
SlangClass subclass) via Pharo's Slang/CAST pipeline into
src/llvmir/src/simd_prims.c, which is compiled once at VM build time into
target-specific vector LLVM IR & native/Wasm SIMD128 object code.

Supported pragmas on LLVMIRSimdPrimitives methods:
  - <llvmirSimdKernel: 'c_symbol_name'>: exported C leaf kernel
  - <llvmirSimdStatic: 'c_helper_name'>: file-local static helper
  - <simd: #v16u8|#v4f32|#v2f64>: portable 128-bit vector lane specification
  - <llvmIntrinsic: #shufflevector|#maskedTail|#reduceOr>: portable vector intrinsic tag
"
Class {
	#name : 'LLVMIRSimdCCodeGenerator',
	#superclass : 'LLVMIRCCodeGenerator',
	#instVars : [
		'simdTypesBySelector',
		'intrinsicsBySelector',
		'staticHelperSelectors'
	],
	#category : 'VMMaker-LLVMIR',
	#package : 'VMMaker',
	#tag : 'LLVMIR'
}

{ #category : 'generation' }
LLVMIRSimdCCodeGenerator class >> generateSimdPrimsString [
	"Translate LLVMIRSimdPrimitives into deterministic C source (LF line endings)."

	| cg stream raw |
	cg := self new.
	cg addClass: LLVMIRSimdPrimitives silently: true.
	stream := WriteStream on: String new.
	cg emitCCodeOn: stream doInlining: false doAssertions: false.
	raw := stream contents copyReplaceAll: String crlf with: String lf.
	raw := raw copyReplaceAll: String cr with: String lf.
	(raw notEmpty and: [ raw last = Character lf ]) ifFalse: [
		raw := raw , String lf ].
	^ raw
]

{ #category : 'generation' }
LLVMIRSimdCCodeGenerator class >> generateSimdPrimsTo: aPathString [
	"Write Slang-generated simd_prims.c to aPathString."

	| content fileRef |
	content := self generateSimdPrimsString.
	fileRef := aPathString asFileReference.
	fileRef ensureDelete.
	fileRef writeStreamDo: [ :ws |
		ws nextPutAll: content ].
	^ content
]

{ #category : 'constants' }
LLVMIRSimdCCodeGenerator class >> validIntrinsics [

	^ #( #shufflevector #maskedTail #reduceOr )
]

{ #category : 'constants' }
LLVMIRSimdCCodeGenerator class >> validSimdTypes [

	^ #( #v16u8 #v4f32 #v2f64 )
]

{ #category : 'constants' }
LLVMIRSimdCCodeGenerator class >> vectorCTypeNames [

	^ #( 'v16u8' 'v16i8' 'v4u32' 'v4i32' 'v4f32' 'v2f64' )
]

{ #category : 'public' }
LLVMIRSimdCCodeGenerator >> addClass: aClass silently: silentlyBoolean [

	super addClass: aClass silently: silentlyBoolean.
	self stripSimAllocStatements
]

{ #category : 'private' }
LLVMIRSimdCCodeGenerator >> collectNonSimd128VarNamesIn: aTNode into: aSet [
	"Collect all variable names referenced outside `#if LLVMIR_HAVE_SIMD128` blocks."

	aTNode ifNil: [ ^ self ].
	aTNode isVariable ifTrue: [
		aSet add: aTNode name.
		^ self ].
	(aTNode isSend and: [
		 aTNode selector == #cppIf:ifTrue: and: [
			 aTNode arguments first isConstant and: [
				 aTNode arguments first value == #'LLVMIR_HAVE_SIMD128' ] ] ]) ifTrue: [
		^ self ].
	aTNode isSend ifTrue: [
		self collectNonSimd128VarNamesIn: aTNode receiver into: aSet.
		aTNode arguments do: [ :arg |
			self collectNonSimd128VarNamesIn: arg into: aSet ].
		^ self ].
	aTNode isAssignment ifTrue: [
		self collectNonSimd128VarNamesIn: aTNode variable into: aSet.
		self collectNonSimd128VarNamesIn: aTNode expression into: aSet.
		^ self ].
	aTNode isReturn ifTrue: [
		self collectNonSimd128VarNamesIn: aTNode expression into: aSet.
		^ self ].
	aTNode isStatementList ifTrue: [
		aTNode statements do: [ :stmt |
			self collectNonSimd128VarNamesIn: stmt into: aSet ].
		^ self ]
]

{ #category : 'template expansion' }
LLVMIRSimdCCodeGenerator >> configureMethodLinkage [

	super configureMethodLinkage.
	methods valuesDo: [ :m |
		(staticHelperSelectors includes: m selector) ifTrue: [
			m static: true.
			m export: false.
			m inline: false ] ]
]

{ #category : 'inlining' }
LLVMIRSimdCCodeGenerator >> doInlining: inlineFlag [
	"All non-<doNotGenerate> methods in LLVMIRSimdPrimitives are explicitly listed in kernelManifest."
]

{ #category : 'C code generator' }
LLVMIRSimdCCodeGenerator >> emitCCodeOn: aStream doInlining: inlineFlag doAssertions: assertionFlag [

	| manifest |
	self doInlining: inlineFlag.
	self inferTypes.
	self prepareMethods.

	methods do: [ :m |
		m removeUnusedTempsAndNilIfRequiredIn: self ].
	self verifyNoForbiddenTypesEmitted.

	self emitFileBannerOn: aStream.
	self emitSimdPreludeOn: aStream.

	manifest := sourceClass kernelManifest.
	manifest do: [ :entry |
		entry isSymbol
			ifFalse: [
				aStream
					lf;
					nextPutAll: '/* =========================================================================';
					lf;
					nextPutAll: ' * ';
					nextPutAll: entry;
					lf;
					nextPutAll: ' * ========================================================================= */';
					lf ]
			ifTrue: [
				| m cast |
				m := methods at: entry ifAbsent: [
					self error: 'Manifest selector missing from translated methods: ' , entry asString ].
				aStream lf.
				cast := m asCASTIn: self.
				self emitMethodCast: cast fromTMethod: m on: aStream ] ]
]

{ #category : 'C code generator' }
LLVMIRSimdCCodeGenerator >> emitFileBannerOn: aStream [

	aStream
		nextPutAll: '/* simd_prims.c - Single-source auto-vectorized Spur64 data-parallel primitive kernels.'; lf;
		nextPutAll: ' *'; lf;
		nextPutAll: ' * DO NOT EDIT BY HAND: generated by Slang (LLVMIRSimdCCodeGenerator) from'; lf;
		nextPutAll: ' * smalltalksrc/VMMaker/LLVMIRSimdPrimitives.class.st (single source of truth) via:'; lf;
		nextPutAll: ' *   scripts/generate-llvmir-simd.sh'; lf;
		nextPutAll: ' *'; lf;
		nextPutAll: ' * Authored once in portable Smalltalk/Slang using <simd: #v16u8|#v4f32|#v2f64>'; lf;
		nextPutAll: ' * and <llvmIntrinsic: #shufflevector|#maskedTail|#reduceOr> so LLVM lowers directly to:'; lf;
		nextPutAll: ' *   - x86-64: baseline SSE2 (pcmpeqb, pmovmskb, addps, mulps, addpd, cmpeqps, paddd)'; lf;
		nextPutAll: ' *   - AArch64: baseline NEON (cmeq.16b, umaxv, fadd.4s, fmul.4s, fadd.2d, fcmeq.4s, add.4s)'; lf;
		nextPutAll: ' *   - WebAssembly: Wasm SIMD128 (v128.load, i8x16.eq, i8x16.shuffle, v128.any_true, f32x4.*, f64x2.*)'; lf;
		nextPutAll: ' *'; lf;
		nextPutAll: ' * Rules:'; lf;
		nextPutAll: ' *   - Pure leaf functions: NO VM headers, NO globals, NO allocations, NO setjmp/longjmp.'; lf;
		nextPutAll: ' *   - Zero over-reads past [ptr, ptr + n): exact scalar or masked tails.'; lf;
		nextPutAll: ' *   - Strict IEEE-754 semantics (-ffp-contract=off, no fast-math).'; lf;
		nextPutAll: ' */'; lf
]

{ #category : 'C code generator' }
LLVMIRSimdCCodeGenerator >> emitMethodCast: aCFunctionDefinitionNode fromTMethod: aTMethod on: aStream [
	"Emit a C function definition, wrapping locals only used inside `#if LLVMIR_HAVE_SIMD128`
	 (including vector-typed locals) in `#if LLVMIR_HAVE_SIMD128 ... #endif` so scalar
	 builds (`LLVMIR_HAVE_SIMD128 == 0`) compile with zero errors and zero warnings."

	| nonSimdVars simdOnlyVars rendered lines |
	nonSimdVars := Set new.
	self collectNonSimd128VarNamesIn: aTMethod parseTree into: nonSimdVars.
	simdOnlyVars := Set new.
	aTMethod locals do: [ :v |
		| decl isVec |
		decl := aTMethod declarations at: v ifAbsent: [ '' ].
		isVec := self class vectorCTypeNames anySatisfy: [ :vt | decl beginsWith: vt , ' ' ].
		(isVec or: [ (nonSimdVars includes: v) not ]) ifTrue: [
			simdOnlyVars add: v ] ].
	rendered := String streamContents: [ :s |
		aCFunctionDefinitionNode prettyPrintOn: s ].
	simdOnlyVars isEmpty ifTrue: [
		aStream nextPutAll: rendered.
		^ self ].
	lines := rendered lines.
	lines do: [ :line |
		| trimmed isSimdDecl |
		trimmed := line trimBoth.
		isSimdDecl := (trimmed endsWith: ';') and: [
			simdOnlyVars anySatisfy: [ :v |
				(trimmed endsWith: ' ' , v , ';')
					or: [ (trimmed endsWith: '*' , v , ';')
					or: [ trimmed includesSubstring: ' ' , v , '[' ] ] ] ].
		isSimdDecl
			ifTrue: [
				aStream
					nextPutAll: '#if LLVMIR_HAVE_SIMD128'; lf;
					nextPutAll: line; lf;
					nextPutAll: '#endif'; lf ]
			ifFalse: [
				aStream
					nextPutAll: line; lf ] ]
]

{ #category : 'C code generator' }
LLVMIRSimdCCodeGenerator >> emitSimdPreludeOn: aStream [

	aStream
		nextPutAll: '#include "simd_prims.h"'; lf;
		lf;
		nextPutAll: '#if !defined(LLVMIR_FORCE_SCALAR) && (defined(__SSE2__) || defined(__ARM_NEON) || defined(__aarch64__) || defined(__wasm_simd128__))'; lf;
		nextPutAll: '#define LLVMIR_HAVE_SIMD128 1'; lf;
		nextPutAll: '#else'; lf;
		nextPutAll: '#define LLVMIR_HAVE_SIMD128 0'; lf;
		nextPutAll: '#endif'; lf;
		lf;
		nextPutAll: '#if LLVMIR_HAVE_SIMD128'; lf;
		nextPutAll: 'typedef uint8_t  v16u8 __attribute__((vector_size(16)));'; lf;
		nextPutAll: 'typedef int8_t   v16i8 __attribute__((vector_size(16)));'; lf;
		nextPutAll: 'typedef uint32_t v4u32 __attribute__((vector_size(16)));'; lf;
		nextPutAll: 'typedef int32_t  v4i32 __attribute__((vector_size(16)));'; lf;
		nextPutAll: 'typedef float    v4f32 __attribute__((vector_size(16)));'; lf;
		nextPutAll: 'typedef double   v2f64 __attribute__((vector_size(16)));'; lf;
		lf;
		nextPutAll: 'static inline v16u8 load_v16u8(const uint8_t *p) { v16u8 v; __builtin_memcpy(&v, p, 16); return v; }'; lf;
		nextPutAll: 'static inline void store_v16u8(uint8_t *p, v16u8 v) { __builtin_memcpy(p, &v, 16); }'; lf;
		nextPutAll: 'static inline v4f32 load_v4f32(const float *p) { v4f32 v; __builtin_memcpy(&v, p, 16); return v; }'; lf;
		nextPutAll: 'static inline v2f64 load_v2f64(const double *p) { v2f64 v; __builtin_memcpy(&v, p, 16); return v; }'; lf;
		lf;
		nextPutAll: 'static inline v16u8 splat_v16u8(uint8_t x) { return (v16u8){ x, x, x, x, x, x, x, x, x, x, x, x, x, x, x, x }; }'; lf;
		nextPutAll: 'static inline v4f32 splat_v4f32(float x) { return (v4f32){ x, x, x, x }; }'; lf;
		nextPutAll: 'static inline v2f64 splat_v2f64(double x) { return (v2f64){ x, x }; }'; lf;
		lf;
		nextPutAll: 'static inline v16u8 masked_load_v16u8(const uint8_t *p, int64_t rem) {'; lf;
		nextPutAll: '    uint8_t tmp[16] = { 0 };'; lf;
		nextPutAll: '    for (int64_t k = 0; k < rem && k < 16; k++) tmp[k] = p[k];'; lf;
		nextPutAll: '    return load_v16u8(tmp);'; lf;
		nextPutAll: '}'; lf;
		nextPutAll: 'static inline void masked_store_v16u8(uint8_t *p, v16u8 v, int64_t rem) {'; lf;
		nextPutAll: '    uint8_t tmp[16];'; lf;
		nextPutAll: '    store_v16u8(tmp, v);'; lf;
		nextPutAll: '    for (int64_t k = 0; k < rem && k < 16; k++) p[k] = tmp[k];'; lf;
		nextPutAll: '}'; lf;
		nextPutAll: 'static inline v4f32 masked_load_v4f32(const float *p, int64_t rem) {'; lf;
		nextPutAll: '    float tmp[4] = { 0.0f, 0.0f, 0.0f, 0.0f };'; lf;
		nextPutAll: '    for (int64_t k = 0; k < rem && k < 4; k++) tmp[k] = p[k];'; lf;
		nextPutAll: '    return load_v4f32(tmp);'; lf;
		nextPutAll: '}'; lf;
		nextPutAll: 'static inline v2f64 masked_load_v2f64(const double *p, int64_t rem) {'; lf;
		nextPutAll: '    double tmp[2] = { 0.0, 0.0 };'; lf;
		nextPutAll: '    for (int64_t k = 0; k < rem && k < 2; k++) tmp[k] = p[k];'; lf;
		nextPutAll: '    return load_v2f64(tmp);'; lf;
		nextPutAll: '}'; lf;
		lf;
		nextPutAll: 'static inline int any_mask_v16i8(v16i8 m) {'; lf;
		nextPutAll: '#if defined(__clang__)'; lf;
		nextPutAll: '    return __builtin_reduce_or((v16u8)m) != 0;'; lf;
		nextPutAll: '#else'; lf;
		nextPutAll: '    uint64_t lo, hi; __builtin_memcpy(&lo, (const uint8_t *)&m, 8); __builtin_memcpy(&hi, (const uint8_t *)&m + 8, 8); return (lo | hi) != 0;'; lf;
		nextPutAll: '#endif'; lf;
		nextPutAll: '}'; lf;
		nextPutAll: 'static inline int any_mask_v4i32(v4i32 m) {'; lf;
		nextPutAll: '#if defined(__clang__)'; lf;
		nextPutAll: '    return __builtin_reduce_or((v4u32)m) != 0;'; lf;
		nextPutAll: '#else'; lf;
		nextPutAll: '    uint64_t lo, hi; __builtin_memcpy(&lo, (const uint8_t *)&m, 8); __builtin_memcpy(&hi, (const uint8_t *)&m + 8, 8); return (lo | hi) != 0;'; lf;
		nextPutAll: '#endif'; lf;
		nextPutAll: '}'; lf;
		nextPutAll: '#endif /* LLVMIR_HAVE_SIMD128 */'; lf
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTAnyMaskV16I8: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'any_mask_v16i8')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTAnyMaskV4I32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'any_mask_v4i32')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTCastF32: tast [

	^ self generateCASTCast: tast to: #float
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTCastF64: tast [

	^ self generateCASTCast: tast to: #double
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTCastU8: tast [

	^ self generateCASTCast: tast to: #uint8_t
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTExtractLane: tast [

	^ CArrayAccessNode
		  array: (tast arguments first asCASTExpressionIn: self)
		  index: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTIsNullU8Ptr: tast [

	^ CBinaryOperatorNode
		  operator: #'=='
		  left: (tast arguments first asCASTExpressionIn: self)
		  right: (CCastExpressionNode
				   type: (CTypeNameNode symbol: 'const uint8_t *')
				   expression: (CConstantNode value: 0))
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTLoadV16U8: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'load_v16u8')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTLoadV2F64: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'load_v2f64')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTLoadV4F32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'load_v4f32')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMaskedLoadV16U8: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'masked_load_v16u8')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMaskedLoadV2F64: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'masked_load_v2f64')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMaskedLoadV4F32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'masked_load_v4f32')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMaskedStoreV16U8: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'masked_store_v16u8')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self).
			  (tast arguments third asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTShuffleVector: tast [

	| maskNode maskVals args |
	maskNode := tast arguments third.
	(maskNode isConstant and: [ maskNode value isArray ]) ifFalse: [
		self error: 'shuffleVector mask must be a literal integer array in ' , self currentMethod selector asString ].
	maskVals := maskNode value.
	args := OrderedCollection new.
	args add: (tast arguments first asCASTExpressionIn: self).
	args add: (tast arguments second asCASTExpressionIn: self).
	maskVals do: [ :lane |
		lane isInteger ifFalse: [
			self error: 'shuffleVector mask entries must be integers' ].
		args add: (CConstantNode value: lane) ].
	^ CCallNode
		  identifier: (CIdentifierNode name: '__builtin_shufflevector')
		  arguments: args asArray
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTSplatV16U8: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'splat_v16u8')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTSplatV2F64: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'splat_v2f64')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTSplatV4F32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'splat_v4f32')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTStoreV16U8: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'store_v16u8')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTUnlikely: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: '__builtin_expect')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (CConstantNode value: 0) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTVecAdd: tast [

	^ CBinaryOperatorNode
		  operator: #+
		  left: (tast arguments first asCASTExpressionIn: self)
		  right: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTVecBitNot: tast [

	^ CUnaryOperatorNode
		  operator: #'~'
		  expression: (tast arguments first asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTVecBitOr: tast [

	^ CBinaryOperatorNode
		  operator: #'|'
		  left: (tast arguments first asCASTExpressionIn: self)
		  right: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTVecEq: tast [

	^ CBinaryOperatorNode
		  operator: #'=='
		  left: (tast arguments first asCASTExpressionIn: self)
		  right: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTVecMul: tast [

	^ CBinaryOperatorNode
		  operator: #*
		  left: (tast arguments first asCASTExpressionIn: self)
		  right: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTVecNeq: tast [

	^ CBinaryOperatorNode
		  operator: #'!='
		  left: (tast arguments first asCASTExpressionIn: self)
		  right: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'initialize-release' }
LLVMIRSimdCCodeGenerator >> initialize [

	super initialize.
	simdTypesBySelector := Dictionary new.
	intrinsicsBySelector := Dictionary new.
	staticHelperSelectors := IdentitySet new
]

{ #category : 'C translation support' }
LLVMIRSimdCCodeGenerator >> initializeCASTTranslationDictionary [

	| custom |
	super initializeCASTTranslationDictionary.
	custom := #(
		#u8:                      #generateCASTCastU8:
		#f32:                     #generateCASTCastF32:
		#f64:                     #generateCASTCastF64:
		#isNullU8Ptr:             #generateCASTIsNullU8Ptr:
		#loadV16U8:               #generateCASTLoadV16U8:
		#storeV16U8:value:        #generateCASTStoreV16U8:
		#loadV4F32:               #generateCASTLoadV4F32:
		#loadV2F64:               #generateCASTLoadV2F64:
		#splatV16U8:              #generateCASTSplatV16U8:
		#splatV4F32:              #generateCASTSplatV4F32:
		#splatV2F64:              #generateCASTSplatV2F64:
		#maskedLoadV16U8:count:   #generateCASTMaskedLoadV16U8:
		#maskedStoreV16U8:value:count: #generateCASTMaskedStoreV16U8:
		#maskedLoadV4F32:count:   #generateCASTMaskedLoadV4F32:
		#maskedLoadV2F64:count:   #generateCASTMaskedLoadV2F64:
		#anyMaskV16I8:            #generateCASTAnyMaskV16I8:
		#anyMaskV4I32:            #generateCASTAnyMaskV4I32:
		#vecEqV16U8:with:         #generateCASTVecEq:
		#vecNeqV16U8:with:        #generateCASTVecNeq:
		#vecEqV4F32:with:         #generateCASTVecEq:
		#vecBitOrV16I8:with:      #generateCASTVecBitOr:
		#vecBitOrV4I32:with:      #generateCASTVecBitOr:
		#vecBitNotV4I32:          #generateCASTVecBitNot:
		#vecAddV4F32:with:        #generateCASTVecAdd:
		#vecMulV4F32:with:        #generateCASTVecMul:
		#vecAddV2F64:with:        #generateCASTVecAdd:
		#vecMulV2F64:with:        #generateCASTVecMul:
		#shuffleV16U8:with:mask:  #generateCASTShuffleVector:
		#shuffleV4F32:with:mask:  #generateCASTShuffleVector:
		#shuffleV2F64:with:mask:  #generateCASTShuffleVector:
		#extractLaneV4F32:at:     #generateCASTExtractLane:
		#extractLaneV2F64:at:     #generateCASTExtractLane:
	).
	1 to: custom size by: 2 do: [ :i |
		castTranslationDict at: (custom at: i) put: (custom at: i + 1) ]
]

{ #category : 'pragma registration' }
LLVMIRSimdCCodeGenerator >> registerPragmasFrom: aClass [

	aClass selectors do: [ :sel |
		| cm |
		cm := aClass compiledMethodAt: sel.
		(cm pragmaAt: #llvmirSimdKernel:) ifNotNil: [ :p |
			selectorTranslations at: sel put: (p argumentAt: 1) asSymbol.
			handlerSelectors add: sel ].
		(cm pragmaAt: #llvmirSimdStatic:) ifNotNil: [ :p |
			selectorTranslations at: sel put: (p argumentAt: 1) asSymbol.
			staticHelperSelectors add: sel ].
		(cm pragmaAt: #simd:) ifNotNil: [ :p |
			| simdSym |
			simdSym := p argumentAt: 1.
			(self class validSimdTypes includes: simdSym) ifFalse: [
				self error: 'Invalid <simd:> pragma `' , simdSym printString , '` in ' , sel asString ].
			simdTypesBySelector at: sel put: simdSym ].
		cm pragmas do: [ :p |
			p selector == #llvmIntrinsic: ifTrue: [
				| intrSym |
				intrSym := p argumentAt: 1.
				(self class validIntrinsics includes: intrSym) ifFalse: [
					self error: 'Invalid <llvmIntrinsic:> pragma `' , intrSym printString , '` in ' , sel asString ].
				(intrinsicsBySelector at: sel ifAbsentPut: [ OrderedCollection new ]) add: intrSym ] ] ]
]

{ #category : 'type inference' }
LLVMIRSimdCCodeGenerator >> returnTypeForSend: sendNode in: aTMethod boundTo: aCalledMethod typeIfNil: typeIfNil [

	sendNode selector caseOf: {
		[ #u8: ] -> [ ^ #uint8_t ].
		[ #f32: ] -> [ ^ #float ].
		[ #f64: ] -> [ ^ #double ].
		[ #isNullU8Ptr: ] -> [ ^ #int ].
		[ #loadV16U8: ] -> [ ^ #v16u8 ].
		[ #splatV16U8: ] -> [ ^ #v16u8 ].
		[ #maskedLoadV16U8:count: ] -> [ ^ #v16u8 ].
		[ #shuffleV16U8:with:mask: ] -> [ ^ #v16u8 ].
		[ #loadV4F32: ] -> [ ^ #v4f32 ].
		[ #splatV4F32: ] -> [ ^ #v4f32 ].
		[ #maskedLoadV4F32:count: ] -> [ ^ #v4f32 ].
		[ #vecAddV4F32:with: ] -> [ ^ #v4f32 ].
		[ #vecMulV4F32:with: ] -> [ ^ #v4f32 ].
		[ #shuffleV4F32:with:mask: ] -> [ ^ #v4f32 ].
		[ #loadV2F64: ] -> [ ^ #v2f64 ].
		[ #splatV2F64: ] -> [ ^ #v2f64 ].
		[ #maskedLoadV2F64:count: ] -> [ ^ #v2f64 ].
		[ #vecAddV2F64:with: ] -> [ ^ #v2f64 ].
		[ #vecMulV2F64:with: ] -> [ ^ #v2f64 ].
		[ #shuffleV2F64:with:mask: ] -> [ ^ #v2f64 ].
		[ #anyMaskV16I8: ] -> [ ^ #int ].
		[ #anyMaskV4I32: ] -> [ ^ #int ].
		[ #vecEqV16U8:with: ] -> [ ^ #v16i8 ].
		[ #vecNeqV16U8:with: ] -> [ ^ #v16i8 ].
		[ #vecBitOrV16I8:with: ] -> [ ^ #v16i8 ].
		[ #vecEqV4F32:with: ] -> [ ^ #v4i32 ].
		[ #vecBitOrV4I32:with: ] -> [ ^ #v4i32 ].
		[ #vecBitNotV4I32: ] -> [ ^ #v4i32 ].
		[ #extractLaneV4F32:at: ] -> [ ^ #float ].
		[ #extractLaneV2F64:at: ] -> [ ^ #double ].
		[ #storeV16U8:value: ] -> [ ^ #void ].
		[ #maskedStoreV16U8:value:count: ] -> [ ^ #void ].
	} otherwise: [ ].

	^ super
		  returnTypeForSend: sendNode
		  in: aTMethod
		  boundTo: aCalledMethod
		  typeIfNil: typeIfNil
]

{ #category : 'template expansion' }
LLVMIRSimdCCodeGenerator >> stripSimAllocStatements [
	"Remove simulation-only `var := self simAllocU8: N` assignments from TMethod parse trees
	 because C declares those stack arrays directly via `<var: ... declareC: 'uint8_t var[N]'>`."

	methods valuesDo: [ :m |
		self stripSimAllocFromStatementList: m parseTree ]
]

{ #category : 'template expansion' }
LLVMIRSimdCCodeGenerator >> stripSimAllocFromStatementList: aTStmtList [

	| filtered |
	aTStmtList isStatementList ifFalse: [ ^ self ].
	filtered := OrderedCollection new.
	aTStmtList statements do: [ :stmt |
		| isSimAlloc |
		isSimAlloc := stmt isAssignment and: [
			stmt expression isSend and: [
				stmt expression selector == #simAllocU8: ] ].
		isSimAlloc ifFalse: [
			stmt nodesDo: [ :sub |
				(sub ~~ stmt and: [ sub isStatementList ]) ifTrue: [
					self stripSimAllocFromStatementList: sub ] ].
			filtered add: stmt ] ].
	aTStmtList statements: filtered asArray
]

{ #category : 'verification' }
LLVMIRSimdCCodeGenerator >> verifyManifestBijection [

	| manifestSyms manifestSet declaredSet missing extra |
	manifestSyms := sourceClass kernelManifest select: [ :e | e isSymbol ].
	manifestSet := manifestSyms asIdentitySet.
	manifestSyms size = manifestSet size ifFalse: [
		self error: 'Duplicate selector in LLVMIRSimdPrimitives class>>kernelManifest' ].
	declaredSet := IdentitySet new
		addAll: handlerSelectors;
		addAll: staticHelperSelectors;
		yourself.
	missing := declaredSet difference: manifestSet.
	extra := manifestSet difference: declaredSet.
	missing isEmpty ifFalse: [
		self error: 'Declared SIMD kernels missing from kernelManifest: ' , missing asArray printString ].
	extra isEmpty ifFalse: [
		self error: 'kernelManifest entries without <llvmirSimdKernel:>/<llvmirSimdStatic:> pragma: ' , extra asArray printString ]
]
