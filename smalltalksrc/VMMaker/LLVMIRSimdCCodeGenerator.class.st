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
  - <llvmIntrinsic: #shufflevector|#maskedTail|#reduceOr|#matrix>: portable vector/matrix intrinsic tag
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
LLVMIRSimdCCodeGenerator class >> matrixCTypeNames [

	^ #( 'm2x2f32' 'm2x2f64' 'm3x3f32' 'm3x3f64' 'm4x4f32' 'm4x4f64' 'm4x1f32' 'm4x1f64' )
]

{ #category : 'constants' }
LLVMIRSimdCCodeGenerator class >> validIntrinsics [

	^ #( #shufflevector #maskedTail #reduceOr #matrix )
]

{ #category : 'constants' }
LLVMIRSimdCCodeGenerator class >> validSimdTypes [

	^ #( #v16u8 #v4u32 #v4i32 #v4f32 #v2f64 )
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

{ #category : 'public' }
LLVMIRSimdCCodeGenerator >> instVarNamesForClass: aClass [
	"Pure leaf SIMD kernels never emit C global variables; simulation-only instVars
	 (such as simulateScalar) stay strictly on the Smalltalk side."

	^ #(  )
]

{ #category : 'private' }
LLVMIRSimdCCodeGenerator >> collectVarNamesIn: aTNode excludingGuard: guardSymbol into: aSet [
	"Collect all variable names referenced outside `#if <guardSymbol>` blocks."

	aTNode ifNil: [ ^ self ].
	aTNode isVariable ifTrue: [
		aSet add: aTNode name.
		^ self ].
	(aTNode isSend and: [
		 aTNode selector == #cppIf:ifTrue: and: [
			 aTNode arguments first isConstant and: [
				 aTNode arguments first value == guardSymbol ] ] ]) ifTrue: [
		^ self ].
	aTNode isSend ifTrue: [
		self collectVarNamesIn: aTNode receiver excludingGuard: guardSymbol into: aSet.
		aTNode arguments do: [ :arg |
			self collectVarNamesIn: arg excludingGuard: guardSymbol into: aSet ].
		^ self ].
	aTNode isAssignment ifTrue: [
		self collectVarNamesIn: aTNode variable excludingGuard: guardSymbol into: aSet.
		self collectVarNamesIn: aTNode expression excludingGuard: guardSymbol into: aSet.
		^ self ].
	aTNode isReturn ifTrue: [
		self collectVarNamesIn: aTNode expression excludingGuard: guardSymbol into: aSet.
		^ self ].
	aTNode isStatementList ifTrue: [
		aTNode statements do: [ :stmt |
			self collectVarNamesIn: stmt excludingGuard: guardSymbol into: aSet ].
		^ self ]
]

{ #category : 'private' }
LLVMIRSimdCCodeGenerator >> collectWasmSimdActiveVarNamesIn: aTNode into: aSet [
	"Collect all variable names referenced when `__wasm_simd128__` IS defined
	 (i.e., skipping the `ifFalse:` branch of `cppIf: (self defined: #'__wasm_simd128__') ifTrue: ... ifFalse: ...`)."

	aTNode ifNil: [ ^ self ].
	aTNode isVariable ifTrue: [
		aSet add: aTNode name.
		^ self ].
	(aTNode isSend and: [
		 aTNode selector == #cppIf:ifTrue:ifFalse: and: [
			 | cond |
			 cond := aTNode arguments first.
			 (cond isConstant and: [ cond value == #'__wasm_simd128__' ]) or: [
				 cond isSend and: [
					 cond selector == #defined: and: [
						 cond arguments first isConstant and: [
							 cond arguments first value == #'__wasm_simd128__' ] ] ] ] ] ]) ifTrue: [
		self collectWasmSimdActiveVarNamesIn: aTNode arguments second into: aSet.
		^ self ].
	aTNode isSend ifTrue: [
		self collectWasmSimdActiveVarNamesIn: aTNode receiver into: aSet.
		aTNode arguments do: [ :arg |
			self collectWasmSimdActiveVarNamesIn: arg into: aSet ].
		^ self ].
	aTNode isAssignment ifTrue: [
		self collectWasmSimdActiveVarNamesIn: aTNode variable into: aSet.
		self collectWasmSimdActiveVarNamesIn: aTNode expression into: aSet.
		^ self ].
	aTNode isReturn ifTrue: [
		self collectWasmSimdActiveVarNamesIn: aTNode expression into: aSet.
		^ self ].
	aTNode isStatementList ifTrue: [
		aTNode statements do: [ :stmt |
			self collectWasmSimdActiveVarNamesIn: stmt into: aSet ].
		^ self ]
]

{ #category : 'private' }
LLVMIRSimdCCodeGenerator >> treeUsesWasmSimdElseGuardIn: aTNode [

	| found |
	found := false.
	aTNode ifNil: [ ^ false ].
	aTNode nodesDo: [ :n |
		(n isSend and: [ n selector == #cppIf:ifTrue:ifFalse: ]) ifTrue: [
			found := true ] ].
	^ found
]

{ #category : 'private' }
LLVMIRSimdCCodeGenerator >> collectNonSimd128VarNamesIn: aTNode into: aSet [
	"Collect all variable names referenced outside `#if LLVMIR_HAVE_SIMD128` blocks."

	self collectVarNamesIn: aTNode excludingGuard: #'LLVMIR_HAVE_SIMD128' into: aSet
]

{ #category : 'private' }
LLVMIRSimdCCodeGenerator >> treeUsesCppGuard: guardSymbol in: aTNode [

	| found |
	found := false.
	aTNode ifNil: [ ^ false ].
	aTNode nodesDo: [ :n |
		(n isSend and: [
			 n selector == #cppIf:ifTrue: and: [
				 n arguments first isConstant and: [
					 n arguments first value == guardSymbol ] ] ]) ifTrue: [
			found := true ] ].
	^ found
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
	 or `#if LLVMIR_HAVE_MATRIX` (including vector-typed and matrix-typed locals) in their
	 corresponding `#if ... #endif` guard inside the local variable declaration prologue
	 ONLY (lines after the function's opening `{` and before the first blank line or
	 executable statement), so scalar builds compile with zero warnings and body statements
	 are never matched."

	| usesSimd usesMatrix usesWasmElse nonSimdVars nonMatrixVars wasmActiveVars simdOnlyVars simdNonWasmVars matrixOnlyVars rendered lines matchesDecl seenOpenBrace inDecls |
	usesSimd := self treeUsesCppGuard: #'LLVMIR_HAVE_SIMD128' in: aTMethod parseTree.
	usesMatrix := self treeUsesCppGuard: #'LLVMIR_HAVE_MATRIX' in: aTMethod parseTree.
	usesWasmElse := usesSimd and: [ self treeUsesWasmSimdElseGuardIn: aTMethod parseTree ].
	nonSimdVars := Set new.
	usesSimd ifTrue: [
		self collectVarNamesIn: aTMethod parseTree excludingGuard: #'LLVMIR_HAVE_SIMD128' into: nonSimdVars ].
	nonMatrixVars := Set new.
	usesMatrix ifTrue: [
		self collectVarNamesIn: aTMethod parseTree excludingGuard: #'LLVMIR_HAVE_MATRIX' into: nonMatrixVars ].
	wasmActiveVars := Set new.
	usesWasmElse ifTrue: [
		self collectWasmSimdActiveVarNamesIn: aTMethod parseTree into: wasmActiveVars ].
	simdOnlyVars := Set new.
	simdNonWasmVars := Set new.
	matrixOnlyVars := Set new.
	aTMethod locals do: [ :v |
		| decl isVec isMat |
		decl := aTMethod declarations at: v ifAbsent: [ '' ].
		isVec := self class vectorCTypeNames anySatisfy: [ :vt | decl beginsWith: vt , ' ' ].
		isMat := self class matrixCTypeNames anySatisfy: [ :mt | decl beginsWith: mt , ' ' ].
		(isMat or: [ usesMatrix and: [ (nonMatrixVars includes: v) not ] ])
			ifTrue: [ matrixOnlyVars add: v ]
			ifFalse: [
				(isVec or: [ usesSimd and: [ (nonSimdVars includes: v) not ] ]) ifTrue: [
					(usesWasmElse and: [ (wasmActiveVars includes: v) not ])
						ifTrue: [ simdNonWasmVars add: v ]
						ifFalse: [ simdOnlyVars add: v ] ] ] ].
	rendered := String streamContents: [ :s |
		aCFunctionDefinitionNode prettyPrintOn: s ].
	(simdOnlyVars isEmpty and: [ simdNonWasmVars isEmpty and: [ matrixOnlyVars isEmpty ] ]) ifTrue: [
		aStream nextPutAll: rendered.
		^ self ].
	matchesDecl := [ :trimmed :varSet |
		(trimmed endsWith: ';') and: [
			varSet anySatisfy: [ :v |
				(trimmed endsWith: ' ' , v , ';')
					or: [ (trimmed endsWith: '*' , v , ';')
					or: [ trimmed includesSubstring: ' ' , v , '[' ] ] ] ] ].
	seenOpenBrace := false.
	inDecls := false.
	lines := rendered lines.
	lines do: [ :line |
		| trimmed |
		trimmed := line trimBoth.
		seenOpenBrace
			ifFalse: [
				trimmed = '{' ifTrue: [
					seenOpenBrace := true.
					inDecls := true ].
				aStream nextPutAll: line; lf ]
			ifTrue: [
				(inDecls and: [
					 trimmed isEmpty
						 or: [ (trimmed includes: $=)
						 or: [ (trimmed beginsWith: '#')
						 or: [ (trimmed beginsWith: 'if ')
						 or: [ (trimmed beginsWith: 'if(')
						 or: [ (trimmed beginsWith: 'while ')
						 or: [ (trimmed beginsWith: 'while(')
						 or: [ (trimmed beginsWith: 'return ')
						 or: [ trimmed = '{' or: [ trimmed = '}' ] ] ] ] ] ] ] ] ] ]) ifTrue: [
					inDecls := false ].
				(inDecls and: [ matchesDecl value: trimmed value: simdNonWasmVars ])
					ifTrue: [
						aStream
							nextPutAll: '#if LLVMIR_HAVE_SIMD128 && !defined(__wasm_simd128__)'; lf;
							nextPutAll: line; lf;
							nextPutAll: '#endif'; lf ]
					ifFalse: [
						(inDecls and: [ matchesDecl value: trimmed value: simdOnlyVars ])
							ifTrue: [
								aStream
									nextPutAll: '#if LLVMIR_HAVE_SIMD128'; lf;
									nextPutAll: line; lf;
									nextPutAll: '#endif'; lf ]
							ifFalse: [
								(inDecls and: [ matchesDecl value: trimmed value: matrixOnlyVars ])
									ifTrue: [
										aStream
											nextPutAll: '#if LLVMIR_HAVE_MATRIX'; lf;
											nextPutAll: line; lf;
											nextPutAll: '#endif'; lf ]
									ifFalse: [
										aStream
											nextPutAll: line; lf ] ] ] ] ]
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
		nextPutAll: 'static inline v4u32 load_v4u32(const void *p) { v4u32 v; __builtin_memcpy(&v, p, 16); return v; }'; lf;
		nextPutAll: 'static inline void store_v4u32(void *p, v4u32 v) { __builtin_memcpy(p, &v, 16); }'; lf;
		nextPutAll: 'static inline v4i32 load_v4i32(const int32_t *p) { v4i32 v; __builtin_memcpy(&v, p, 16); return v; }'; lf;
		nextPutAll: 'static inline __attribute__((unused)) void store_v4i32(int32_t *p, v4i32 v) { __builtin_memcpy(p, &v, 16); }'; lf;
		nextPutAll: 'static inline v4f32 load_v4f32(const float *p) { v4f32 v; __builtin_memcpy(&v, p, 16); return v; }'; lf;
		nextPutAll: 'static inline v2f64 load_v2f64(const double *p) { v2f64 v; __builtin_memcpy(&v, p, 16); return v; }'; lf;
		nextPutAll: 'static inline void store_v2f64(double *p, v2f64 v) { __builtin_memcpy(p, &v, 16); }'; lf;
		lf;
		nextPutAll: 'static inline v16u8 splat_v16u8(uint8_t x) { return (v16u8){ x, x, x, x, x, x, x, x, x, x, x, x, x, x, x, x }; }'; lf;
		nextPutAll: 'static inline v4u32 splat_v4u32(uint32_t x) { return (v4u32){ x, x, x, x }; }'; lf;
		nextPutAll: 'static inline __attribute__((unused)) v4i32 splat_v4i32(int32_t x) { return (v4i32){ x, x, x, x }; }'; lf;
		nextPutAll: 'static inline v4f32 splat_v4f32(float x) { return (v4f32){ x, x, x, x }; }'; lf;
		nextPutAll: 'static inline v2f64 splat_v2f64(double x) { return (v2f64){ x, x }; }'; lf;
		lf;
		nextPutAll: 'static inline v4u32 min_v4u32(v4u32 a, v4u32 b) { v4u32 m = (v4u32)(a < b); return (a & m) | (b & ~m); }'; lf;
		nextPutAll: 'static inline v4u32 max_v4u32(v4u32 a, v4u32 b) { v4u32 m = (v4u32)(a > b); return (a & m) | (b & ~m); }'; lf;
		nextPutAll: 'static inline v4i32 min_v4i32(v4i32 a, v4i32 b) { v4u32 m = (v4u32)(a < b); return (v4i32)(((v4u32)a & m) | ((v4u32)b & ~m)); }'; lf;
		nextPutAll: 'static inline v4i32 max_v4i32(v4i32 a, v4i32 b) { v4u32 m = (v4u32)(a > b); return (v4i32)(((v4u32)a & m) | ((v4u32)b & ~m)); }'; lf;
		nextPutAll: 'static inline v2f64 min_v2f64(v2f64 a, v2f64 b) { return (v2f64){ (a[0] != a[0]) ? a[0] : ((a[0] < b[0]) ? a[0] : b[0]), (a[1] != a[1]) ? a[1] : ((a[1] < b[1]) ? a[1] : b[1]) }; }'; lf;
		nextPutAll: 'static inline v2f64 max_v2f64(v2f64 a, v2f64 b) { return (v2f64){ (a[0] != a[0]) ? a[0] : ((a[0] > b[0]) ? a[0] : b[0]), (a[1] != a[1]) ? a[1] : ((a[1] > b[1]) ? a[1] : b[1]) }; }'; lf;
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
		nextPutAll: '#endif /* LLVMIR_HAVE_SIMD128 */'; lf;
		lf;
		nextPutAll: '#if !defined(LLVMIR_FORCE_SCALAR) && defined(__clang__)'; lf;
		nextPutAll: '#ifdef __has_extension'; lf;
		nextPutAll: '#if __has_extension(matrix_types)'; lf;
		nextPutAll: '#define LLVMIR_HAVE_MATRIX 1'; lf;
		nextPutAll: '#endif'; lf;
		nextPutAll: '#endif'; lf;
		nextPutAll: '#endif'; lf;
		nextPutAll: '#ifndef LLVMIR_HAVE_MATRIX'; lf;
		nextPutAll: '#define LLVMIR_HAVE_MATRIX 0'; lf;
		nextPutAll: '#endif'; lf;
		lf;
		nextPutAll: '#if LLVMIR_HAVE_MATRIX'; lf;
		nextPutAll: 'typedef float  m2x2f32 __attribute__((matrix_type(2, 2)));'; lf;
		nextPutAll: 'typedef double m2x2f64 __attribute__((matrix_type(2, 2)));'; lf;
		nextPutAll: 'typedef float  m3x3f32 __attribute__((matrix_type(3, 3)));'; lf;
		nextPutAll: 'typedef double m3x3f64 __attribute__((matrix_type(3, 3)));'; lf;
		nextPutAll: 'typedef float  m4x4f32 __attribute__((matrix_type(4, 4)));'; lf;
		nextPutAll: 'typedef double m4x4f64 __attribute__((matrix_type(4, 4)));'; lf;
		nextPutAll: 'typedef float  m4x1f32 __attribute__((matrix_type(4, 1)));'; lf;
		nextPutAll: 'typedef double m4x1f64 __attribute__((matrix_type(4, 1)));'; lf;
		nextPutAll: 'static inline m4x4f32 zero_m4x4f32(void) { m4x4f32 z; __builtin_memset(&z, 0, sizeof(z)); return z; }'; lf;
		nextPutAll: 'static inline m4x4f64 zero_m4x4f64(void) { m4x4f64 z; __builtin_memset(&z, 0, sizeof(z)); return z; }'; lf;
		nextPutAll: '#endif /* LLVMIR_HAVE_MATRIX */'; lf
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
LLVMIRSimdCCodeGenerator >> generateCASTLoadV4I32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'load_v4i32')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTLoadV4U32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'load_v4u32')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTLShrU32: tast [

	^ CBinaryOperatorNode
		  operator: #'>>'
		  left: (CCastExpressionNode
				   type: (CTypeNameNode symbol: #uint32_t)
				   expression: (tast arguments first asCASTExpressionIn: self))
		  right: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTShlU32: tast [

	^ CBinaryOperatorNode
		  operator: #'<<'
		  left: (CCastExpressionNode
				   type: (CTypeNameNode symbol: #uint32_t)
				   expression: (tast arguments first asCASTExpressionIn: self))
		  right: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTSignbitF64: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: '__builtin_signbit')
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
LLVMIRSimdCCodeGenerator >> generateCASTMatrixLoad: tast rows: r cols: c [

	^ CCallNode
		  identifier: (CIdentifierNode name: '__builtin_matrix_column_major_load')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (CConstantNode value: r).
			  (CConstantNode value: c).
			  (CCastExpressionNode
				   type: (CTypeNameNode symbol: #uint64_t)
				   expression: (tast arguments second asCASTExpressionIn: self)) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMatrixLoad2x2: tast [

	^ self generateCASTMatrixLoad: tast rows: 2 cols: 2
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMatrixLoad3x3: tast [

	^ self generateCASTMatrixLoad: tast rows: 3 cols: 3
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMatrixLoad4x1: tast [

	^ self generateCASTMatrixLoad: tast rows: 4 cols: 1
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMatrixLoad4x4: tast [

	^ self generateCASTMatrixLoad: tast rows: 4 cols: 4
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMatrixStore: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: '__builtin_matrix_column_major_store')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self).
			  (CCastExpressionNode
				   type: (CTypeNameNode symbol: #uint64_t)
				   expression: (tast arguments third asCASTExpressionIn: self)) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMatrixTranspose: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: '__builtin_matrix_transpose')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMaxV2F64: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'max_v2f64')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMaxV4I32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'max_v4i32')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMaxV4U32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'max_v4u32')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMinV2F64: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'min_v2f64')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMinV4I32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'min_v4i32')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTMinV4U32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'min_v4u32')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTZeroM4x4F32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'zero_m4x4f32')
		  arguments: #()
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTZeroM4x4F64: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'zero_m4x4f64')
		  arguments: #()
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
LLVMIRSimdCCodeGenerator >> generateCASTSplatV4I32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'splat_v4i32')
		  arguments: { (tast arguments first asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTSplatV4U32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'splat_v4u32')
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
LLVMIRSimdCCodeGenerator >> generateCASTStoreV2F64: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'store_v2f64')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTStoreV4I32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'store_v4i32')
		  arguments: {
			  (tast arguments first asCASTExpressionIn: self).
			  (tast arguments second asCASTExpressionIn: self) }
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTStoreV4U32: tast [

	^ CCallNode
		  identifier: (CIdentifierNode name: 'store_v4u32')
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
LLVMIRSimdCCodeGenerator >> generateCASTVecBitAnd: tast [

	^ CBinaryOperatorNode
		  operator: #'&'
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
LLVMIRSimdCCodeGenerator >> generateCASTVecBitXor: tast [

	^ CBinaryOperatorNode
		  operator: #'^'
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

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTVecShl: tast [

	^ CBinaryOperatorNode
		  operator: #'<<'
		  left: (tast arguments first asCASTExpressionIn: self)
		  right: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTVecShr: tast [

	^ CBinaryOperatorNode
		  operator: #'>>'
		  left: (tast arguments first asCASTExpressionIn: self)
		  right: (tast arguments second asCASTExpressionIn: self)
]

{ #category : 'CAST translation' }
LLVMIRSimdCCodeGenerator >> generateCASTVecSub: tast [

	^ CBinaryOperatorNode
		  operator: #-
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
		#u32:                     #generateCASTCastU32:
		#u64:                     #generateCASTCastU64:
		#i32:                     #generateCASTCastI32:
		#i64:                     #generateCASTCastI64:
		#f32:                     #generateCASTCastF32:
		#f64:                     #generateCASTCastF64:
		#lshrU32:by:              #generateCASTLShrU32:
		#shlU32:by:               #generateCASTShlU32:
		#signbitF64:              #generateCASTSignbitF64:
		#isNullU8Ptr:             #generateCASTIsNullU8Ptr:
		#loadV16U8:               #generateCASTLoadV16U8:
		#storeV16U8:value:        #generateCASTStoreV16U8:
		#loadV4U32:               #generateCASTLoadV4U32:
		#storeV4U32:value:        #generateCASTStoreV4U32:
		#loadV4I32:               #generateCASTLoadV4I32:
		#storeV4I32:value:        #generateCASTStoreV4I32:
		#loadV4F32:               #generateCASTLoadV4F32:
		#loadV2F64:               #generateCASTLoadV2F64:
		#storeV2F64:value:        #generateCASTStoreV2F64:
		#splatV16U8:              #generateCASTSplatV16U8:
		#splatV4U32:              #generateCASTSplatV4U32:
		#splatV4I32:              #generateCASTSplatV4I32:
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
		#vecNeqV4U32:with:        #generateCASTVecNeq:
		#vecBitOrV16I8:with:      #generateCASTVecBitOr:
		#vecBitOrV4I32:with:      #generateCASTVecBitOr:
		#vecBitNotV4I32:          #generateCASTVecBitNot:
		#vecAddV4U32:with:        #generateCASTVecAdd:
		#vecSubV4U32:with:        #generateCASTVecSub:
		#vecMulV4U32:with:        #generateCASTVecMul:
		#vecBitAndV4U32:with:     #generateCASTVecBitAnd:
		#vecBitOrV4U32:with:      #generateCASTVecBitOr:
		#vecBitXorV4U32:with:     #generateCASTVecBitXor:
		#vecShlV4U32:by:          #generateCASTVecShl:
		#vecShrV4U32:by:          #generateCASTVecShr:
		#vecMinV4U32:with:        #generateCASTMinV4U32:
		#vecMaxV4U32:with:        #generateCASTMaxV4U32:
		#vecAddV4I32:with:        #generateCASTVecAdd:
		#vecMulV4I32:with:        #generateCASTVecMul:
		#vecMinV4I32:with:        #generateCASTMinV4I32:
		#vecMaxV4I32:with:        #generateCASTMaxV4I32:
		#vecAddV4F32:with:        #generateCASTVecAdd:
		#vecMulV4F32:with:        #generateCASTVecMul:
		#vecAddV2F64:with:        #generateCASTVecAdd:
		#vecSubV2F64:with:        #generateCASTVecSub:
		#vecMulV2F64:with:        #generateCASTVecMul:
		#vecMinV2F64:with:        #generateCASTMinV2F64:
		#vecMaxV2F64:with:        #generateCASTMaxV2F64:
		#shuffleV16U8:with:mask:  #generateCASTShuffleVector:
		#shuffleV4F32:with:mask:  #generateCASTShuffleVector:
		#shuffleV2F64:with:mask:  #generateCASTShuffleVector:
		#extractLaneV4U32:at:     #generateCASTExtractLane:
		#extractLaneV4I32:at:     #generateCASTExtractLane:
		#extractLaneV4F32:at:     #generateCASTExtractLane:
		#extractLaneV2F64:at:     #generateCASTExtractLane:
		#matLoadM2x2F32:stride:   #generateCASTMatrixLoad2x2:
		#matLoadM2x2F64:stride:   #generateCASTMatrixLoad2x2:
		#matLoadM3x3F32:stride:   #generateCASTMatrixLoad3x3:
		#matLoadM3x3F64:stride:   #generateCASTMatrixLoad3x3:
		#matLoadM4x4F32:stride:   #generateCASTMatrixLoad4x4:
		#matLoadM4x4F64:stride:   #generateCASTMatrixLoad4x4:
		#matLoadM4x1F32:stride:   #generateCASTMatrixLoad4x1:
		#matLoadM4x1F64:stride:   #generateCASTMatrixLoad4x1:
		#matStoreM2x2F32:to:stride: #generateCASTMatrixStore:
		#matStoreM2x2F64:to:stride: #generateCASTMatrixStore:
		#matStoreM3x3F32:to:stride: #generateCASTMatrixStore:
		#matStoreM3x3F64:to:stride: #generateCASTMatrixStore:
		#matStoreM4x4F32:to:stride: #generateCASTMatrixStore:
		#matStoreM4x4F64:to:stride: #generateCASTMatrixStore:
		#matStoreM4x1F32:to:stride: #generateCASTMatrixStore:
		#matStoreM4x1F64:to:stride: #generateCASTMatrixStore:
		#matTransposeM4x4F32:     #generateCASTMatrixTranspose:
		#matTransposeM4x4F64:     #generateCASTMatrixTranspose:
		#matMulM2x2F32:with:      #generateCASTVecMul:
		#matMulM2x2F64:with:      #generateCASTVecMul:
		#matMulM3x3F32:with:      #generateCASTVecMul:
		#matMulM3x3F64:with:      #generateCASTVecMul:
		#matMulM4x4F32:with:      #generateCASTVecMul:
		#matMulM4x4F64:with:      #generateCASTVecMul:
		#matMulM4x4By4x1F32:with: #generateCASTVecMul:
		#matMulM4x4By4x1F64:with: #generateCASTVecMul:
		#matAddM4x4F32:with:      #generateCASTVecAdd:
		#matAddM4x4F64:with:      #generateCASTVecAdd:
		#matScaleM4x4F32:by:      #generateCASTVecMul:
		#matScaleM4x4F64:by:      #generateCASTVecMul:
		#zeroM4x4F32              #generateCASTZeroM4x4F32:
		#zeroM4x4F64              #generateCASTZeroM4x4F64:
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
		[ #u32: ] -> [ ^ #uint32_t ].
		[ #u64: ] -> [ ^ #uint64_t ].
		[ #i32: ] -> [ ^ #int32_t ].
		[ #i64: ] -> [ ^ #int64_t ].
		[ #f32: ] -> [ ^ #float ].
		[ #f64: ] -> [ ^ #double ].
		[ #lshrU32:by: ] -> [ ^ #uint32_t ].
		[ #shlU32:by: ] -> [ ^ #uint32_t ].
		[ #isNullU8Ptr: ] -> [ ^ #int ].
		[ #loadV16U8: ] -> [ ^ #v16u8 ].
		[ #splatV16U8: ] -> [ ^ #v16u8 ].
		[ #maskedLoadV16U8:count: ] -> [ ^ #v16u8 ].
		[ #shuffleV16U8:with:mask: ] -> [ ^ #v16u8 ].
		[ #loadV4U32: ] -> [ ^ #v4u32 ].
		[ #splatV4U32: ] -> [ ^ #v4u32 ].
		[ #vecAddV4U32:with: ] -> [ ^ #v4u32 ].
		[ #vecSubV4U32:with: ] -> [ ^ #v4u32 ].
		[ #vecMulV4U32:with: ] -> [ ^ #v4u32 ].
		[ #vecBitAndV4U32:with: ] -> [ ^ #v4u32 ].
		[ #vecBitOrV4U32:with: ] -> [ ^ #v4u32 ].
		[ #vecBitXorV4U32:with: ] -> [ ^ #v4u32 ].
		[ #vecShlV4U32:by: ] -> [ ^ #v4u32 ].
		[ #vecShrV4U32:by: ] -> [ ^ #v4u32 ].
		[ #vecMinV4U32:with: ] -> [ ^ #v4u32 ].
		[ #vecMaxV4U32:with: ] -> [ ^ #v4u32 ].
		[ #loadV4I32: ] -> [ ^ #v4i32 ].
		[ #splatV4I32: ] -> [ ^ #v4i32 ].
		[ #vecAddV4I32:with: ] -> [ ^ #v4i32 ].
		[ #vecMulV4I32:with: ] -> [ ^ #v4i32 ].
		[ #vecMinV4I32:with: ] -> [ ^ #v4i32 ].
		[ #vecMaxV4I32:with: ] -> [ ^ #v4i32 ].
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
		[ #vecSubV2F64:with: ] -> [ ^ #v2f64 ].
		[ #vecMulV2F64:with: ] -> [ ^ #v2f64 ].
		[ #vecMinV2F64:with: ] -> [ ^ #v2f64 ].
		[ #vecMaxV2F64:with: ] -> [ ^ #v2f64 ].
		[ #shuffleV2F64:with:mask: ] -> [ ^ #v2f64 ].
		[ #anyMaskV16I8: ] -> [ ^ #int ].
		[ #anyMaskV4I32: ] -> [ ^ #int ].
		[ #vecEqV16U8:with: ] -> [ ^ #v16i8 ].
		[ #vecNeqV16U8:with: ] -> [ ^ #v16i8 ].
		[ #vecBitOrV16I8:with: ] -> [ ^ #v16i8 ].
		[ #vecEqV4F32:with: ] -> [ ^ #v4i32 ].
		[ #vecNeqV4U32:with: ] -> [ ^ #v4i32 ].
		[ #vecBitOrV4I32:with: ] -> [ ^ #v4i32 ].
		[ #vecBitNotV4I32: ] -> [ ^ #v4i32 ].
		[ #extractLaneV4U32:at: ] -> [ ^ #uint32_t ].
		[ #extractLaneV4I32:at: ] -> [ ^ #int32_t ].
		[ #extractLaneV4F32:at: ] -> [ ^ #float ].
		[ #extractLaneV2F64:at: ] -> [ ^ #double ].
		[ #storeV16U8:value: ] -> [ ^ #void ].
		[ #storeV4U32:value: ] -> [ ^ #void ].
		[ #storeV4I32:value: ] -> [ ^ #void ].
		[ #storeV2F64:value: ] -> [ ^ #void ].
		[ #maskedStoreV16U8:value:count: ] -> [ ^ #void ].
		[ #matLoadM2x2F32:stride: ] -> [ ^ #m2x2f32 ].
		[ #matLoadM2x2F64:stride: ] -> [ ^ #m2x2f64 ].
		[ #matLoadM3x3F32:stride: ] -> [ ^ #m3x3f32 ].
		[ #matLoadM3x3F64:stride: ] -> [ ^ #m3x3f64 ].
		[ #matLoadM4x4F32:stride: ] -> [ ^ #m4x4f32 ].
		[ #matLoadM4x4F64:stride: ] -> [ ^ #m4x4f64 ].
		[ #matLoadM4x1F32:stride: ] -> [ ^ #m4x1f32 ].
		[ #matLoadM4x1F64:stride: ] -> [ ^ #m4x1f64 ].
		[ #matTransposeM4x4F32: ] -> [ ^ #m4x4f32 ].
		[ #matTransposeM4x4F64: ] -> [ ^ #m4x4f64 ].
		[ #matMulM2x2F32:with: ] -> [ ^ #m2x2f32 ].
		[ #matMulM2x2F64:with: ] -> [ ^ #m2x2f64 ].
		[ #matMulM3x3F32:with: ] -> [ ^ #m3x3f32 ].
		[ #matMulM3x3F64:with: ] -> [ ^ #m3x3f64 ].
		[ #matMulM4x4F32:with: ] -> [ ^ #m4x4f32 ].
		[ #matMulM4x4F64:with: ] -> [ ^ #m4x4f64 ].
		[ #matMulM4x4By4x1F32:with: ] -> [ ^ #m4x1f32 ].
		[ #matMulM4x4By4x1F64:with: ] -> [ ^ #m4x1f64 ].
		[ #matAddM4x4F32:with: ] -> [ ^ #m4x4f32 ].
		[ #matAddM4x4F64:with: ] -> [ ^ #m4x4f64 ].
		[ #matScaleM4x4F32:by: ] -> [ ^ #m4x4f32 ].
		[ #matScaleM4x4F64:by: ] -> [ ^ #m4x4f64 ].
		[ #zeroM4x4F32 ] -> [ ^ #m4x4f32 ].
		[ #zeroM4x4F64 ] -> [ ^ #m4x4f64 ].
		[ #matStoreM2x2F32:to:stride: ] -> [ ^ #void ].
		[ #matStoreM2x2F64:to:stride: ] -> [ ^ #void ].
		[ #matStoreM3x3F32:to:stride: ] -> [ ^ #void ].
		[ #matStoreM3x3F64:to:stride: ] -> [ ^ #void ].
		[ #matStoreM4x4F32:to:stride: ] -> [ ^ #void ].
		[ #matStoreM4x4F64:to:stride: ] -> [ ^ #void ].
		[ #matStoreM4x1F32:to:stride: ] -> [ ^ #void ].
		[ #matStoreM4x1F64:to:stride: ] -> [ ^ #void ].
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
				#( #simAllocU8: #simAllocU32: #simAllocF32: #simAllocF64: ) includes: stmt expression selector ] ].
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
