"
Canonical Spur64 SistaV1 bytecode & superinstruction specification for Pharo's
Unified LLVM IR Instruction Representation (Option 3 — Slang Authoring Frontend).

Every `bc*` method in this class is real, executable Smalltalk:
  1. Translated by LLVMIRCCodeGenerator (Slang/CAST) into src/llvmir/src/bytecodes.c,
     then compiled once at build time into canonical.ll for Pass 1 (Native & Wasm
     interpreters), Pass 2 (Copy-and-Patch JIT), and Pass 3 (Offline Whole-Method AOT).
  2. Executed directly in Pharo via LLVMIRBytecodeSimulator for SUnit testing and
     debugging without compiling C.

Design invariants:
  1. Real Spur64 object headers, forwarding checks, SmallInteger/Character/SmallFloat64
     tagging, immutability bit, and remembered-set write barriers.
  2. Real StackInterpreter StackPage frames (FoxCallerSavedIP .. FoxIFReceiver), 100%
     compatible with Spur GC stack marking, Context marriage, and debugger.
  3. Speculative guards peek the stack and check all preconditions BEFORE mutating
     stack or heap, so any cold fallback sees the exact original stack state.
"
Class {
	#name : 'LLVMIRBytecodes',
	#superclass : 'SlangClass',
	#pools : [
		'LLVMIRSpur64Constants'
	],
	#category : 'VMMaker-LLVMIR',
	#package : 'VMMaker',
	#tag : 'LLVMIR'
}

{ #category : 'translation' }
LLVMIRBytecodes class >> handlerManifest [
	"Ordered manifest of section banners (Strings) and generated selectors (Symbols).
	 Preserves exact function order in bytecodes.c and canonical.ll."

	^ #(
		'Pushes (0..83)'
		#bcPushIvar
		#bcPushLitVar
		#bcPushLit
		#bcPushTemp
		#bcPushRcvr
		#bcPushTrue
		#bcPushFalse
		#bcPushNil
		#bcPushZero
		#bcPushOne
		#bcPushThisContext
		#bcDup

		'Returns (88..94) & ExtNop (95)'
		#bcReturnRcvr
		#bcReturnTrue
		#bcReturnFalse
		#bcReturnNil
		#bcReturnTop
		#bcReturnNilBlock
		#bcReturnTopBlock
		#bcExtNop

		'Special Arithmetic & Comparison Bytecodes (96..111)'
		#bcSendAdd
		#bcSendSub
		#bcSendLt
		#bcSendGt
		#bcSendLe
		#bcSendGe
		#bcSendEq
		#bcSendNe
		#bcSendMul
		#bcSendDiv
		#bcSendMod
		#bcSendBitshift
		#bcSendIntdiv
		#bcSendBitand
		#bcSendBitor

		'Special Array/String/Object/Closure Bytecodes (112..127)'
		#bcSendAt
		#bcSendAtPut
		#bcSendSize
		#bcSendIdentical
		#bcSendNotIdentical
		#bcSendClass
		#bcSendValue0
		#bcSendValue1
		#spur64IsPointCoord:
		#bcSendMakePoint
		#bcSendPointX
		#bcSendPointY
		#bcSendSpecial

		'Literal Sends (128..175)'
		#bcSendLit0
		#bcSendLit1
		#bcSendLit2

		'Short Jumps (176..199), Stores & Pop (200..216)'
		#bcJumpShort
		#bcJumpTrueShort
		#bcJumpFalseShort
		#bcPopStoreIvar
		#bcPopStoreTemp
		#bcPop

		'Extended 2-Byte & 3-Byte SistaV1 Bytecodes (225..253)'
		#bcExtbJump
		#bcPushIvarU8
		#bcPushLitVarU8
		#bcPushLitU8
		#bcPushTempU8
		#bcPushNewArray
		#bcPushIntU8
		#bcPushCharU8
		#bcSendExt
		#bcSendSuperExt
		#bcJumpU8
		#bcJumpTrueU8
		#bcJumpFalseU8
		#bcPopStoreIvarU8
		#bcStoreIvarU8
		#bcPopStoreTempU8
		#bcStoreTempU8
		#bcPushFullClosure
		#bcPushRemoteTemp
		#bcStoreRemoteTemp
		#bcPopStoreRemoteTemp

		'Pass 2 Copy-and-Patch Canonical Helpers & Fused Superinstructions'
		#bcJitFlushTos
		#bcJitColdFallback
		#bcJitJumpFwd
		#bcJitJumpBack
		#bcJitPushSmiImm
		#bcJitPushTempFp
		#bcJitPopStoreTempFp
		#bcJitStoreTempFp
		#bcJitSendPic0
		#bcJitSendPic1
		#bcJitSendPic2
		#bcJitSendPicN
		#bcJitSendPicSpecial0
		#bcJitSendPicSpecial1
		#bcJitSendPicSpecial2
		#bcFusedLtJfalse
		#bcFusedGtJfalse
		#bcFusedLeJfalse
		#bcFusedGeJfalse
		#bcFusedEqJfalse
		#bcFusedNeJfalse
		#bcFusedLtJtrue
		#bcFusedGtJtrue
		#bcFusedLeJtrue
		#bcFusedGeJtrue
		#bcFusedEqJtrue
		#bcFusedNeJtrue
		#bcFusedIdentJfalse
		#bcFusedIdentJtrue
		#bcFusedNotIdentJfalse
		#bcFusedNotIdentJtrue
		#bcFusedAddImm
		#bcFusedLtImmJfalse
		#bcFusedLeImmJfalse
		#bcFusedAddTemp
		#bcFusedSubTemp
		#bcFusedLeTempJfalse
		#bcFusedLtTempJfalse
		#bcFusedAdd1TempStore
		#bcFusedSub1TempStore
		#bcFusedAddTempsStore
		#bcFusedIsNilJfalse
		#bcFusedIsNilJtrue
		#bcFusedDupIsNilJfalse
		#bcFusedDupIsNilJtrue
		#bcFusedPushIvarRetTop
		#bcFusedPushTempRetTop
		#bcFusedPushRcvrSendPic0
		#bcFusedPushTempSendPic0
	)
]

{ #category : 'translation' }
LLVMIRBytecodes class >> requiredMethodNames: options [

	^ self handlerManifest select: [ :entry | entry isSymbol ]
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> add: x with: y overflowInto: setterBlock [
	"Signed 64-bit two's-complement addition with overflow detection.
	 Translated to `__builtin_add_overflow(x, y, &out)`."
	<doNotGenerate>

	| sum wrapped |
	self assert: (x >= -9223372036854775808 and: [ x <= 9223372036854775807 ]).
	self assert: (y >= -9223372036854775808 and: [ y <= 9223372036854775807 ]).
	sum := x + y.
	wrapped := self i64: sum.
	setterBlock value: wrapped.
	^ sum < -9223372036854775808 or: [ sum > 9223372036854775807 ]
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> addressOf: aValue put: setterBlock [
	"Simulation support for out-parameter address passing (`&var` in C)."
	<doNotGenerate>

	^ setterBlock
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> ashr: x by: shift [
	"Arithmetic right shift of signed 64-bit integer x by shift (0..63)."
	<doNotGenerate>

	self assert: (shift >= 0 and: [ shift < 64 ]).
	^ (self i64: x) bitShift: shift negated
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcDup [
	<llvmirHandler: 'bc_dup'>
	<returnTypeC: #Oop>
	| v |
	<var: #v type: #Oop>
	v := self vmStackPeek: 0.
	self vmStackPush: v.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - returns' }
LLVMIRBytecodes >> bcExtNop [
	<llvmirHandler: 'bc_ext_nop'>
	<returnTypeC: #Oop>
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcExtbJump [
	<llvmirHandler: 'bc_extb_jump'>
	<returnTypeC: #Oop>
	| off lo hi |
	<var: #off type: #int32_t>
	<var: #lo type: #int32_t>
	<var: #hi type: #int32_t>
	"Fast path for SistaV1 extB + extUnconditionalJump (loop back-edge or long jump)"
	(self likely: (self vmImmU8: 2) = (self u32Const: 237)) ifTrue: [
		lo := self i32: (self vmImmU8: 3).
		hi := self vmImmI8: 1.
		off := lo + (hi * 256).
		off < 0 ifTrue: [ ^ self vmBranchBackRel: off byteLen: 4 ].
		^ self vmBranchRel: off byteLen: 4 ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedAdd1TempStore [
	<llvmirHandler: 'bc_fused_add1_temp_store'>
	<returnTypeC: #Oop>
	| v s |
	<var: #v type: #Oop>
	<var: #s type: #Oop>
	v := self vmGetTempFpOff: self vmImmI32.
	(self likely: (v bitAnd: 1) ~= 0) ifTrue: [
		(self likely: (self add: v with: (self oop: 8) overflowInto: (self addressOf: s put: [ :val | s := val ])) not) ifTrue: [
			self vmSetTempFpOff: self vmImmI321 val: s.
			^ self vmDispatchNext: 0 ] ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedAddImm [
	<llvmirHandler: 'bc_fused_add_imm'>
	<returnTypeC: #Oop>
	| v res |
	<var: #v type: #Oop>
	<var: #res type: #Oop>
	v := self vmStackPeek: 0.
	(self likely: (v bitAnd: 1) ~= 0) ifTrue: [
		(self likely: (self add: v with: (self oop: (self i64: self vmImmI32)) overflowInto: (self addressOf: res put: [ :val | res := val ])) not) ifTrue: [
			self vmStackReplaceTop: res.
			^ self vmDispatchNext: 0 ] ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedAddTemp [
	<llvmirHandler: 'bc_fused_add_temp'>
	<returnTypeC: #Oop>
	| r a s |
	<var: #r type: #Oop>
	<var: #a type: #Oop>
	<var: #s type: #Oop>
	r := self vmStackPeek: 0.
	a := self vmGetTempFpOff: self vmImmI32.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		(self likely: (self add: r with: (self oop: (self subU64: (self uoop: a) by: (self u64Const: 1))) overflowInto: (self addressOf: s put: [ :val | s := val ])) not) ifTrue: [
			self vmStackReplaceTop: s.
			^ self vmDispatchNext: 0 ] ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedAddTempsStore [
	<llvmirHandler: 'bc_fused_add_temps_store'>
	<returnTypeC: #Oop>
	| offA r a s |
	<var: #offA type: #int64_t>
	<var: #r type: #Oop>
	<var: #a type: #Oop>
	<var: #s type: #Oop>
	offA := self vmImmI32.
	r := self vmGetTempFpOff: offA.
	a := self vmGetTempFpOff: self vmImmI321.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		(self likely: (self add: r with: (self oop: (self subU64: (self uoop: a) by: (self u64Const: 1))) overflowInto: (self addressOf: s put: [ :val | s := val ])) not) ifTrue: [
			self vmSetTempFpOff: offA val: s.
			^ self vmDispatchNext: 0 ] ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedDupIsNilJfalse [
	<llvmirHandler: 'bc_fused_dup_is_nil_jfalse'>
	<returnTypeC: #Oop>
	| r nilV |
	<var: #r type: #Oop>
	<var: #nilV type: #Oop>
	r := self vmStackPeek: 0.
	nilV := self vmNil.
	(r ~= nilV and: [ self unlikely: (self spur64IsForwarded: r) ]) ifTrue: [
		^ self vmColdGeneric ].
	self vmStackFlush.
	^ self vmBranchCondI1: (self boolToU32: r ~= nilV)
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedDupIsNilJtrue [
	<llvmirHandler: 'bc_fused_dup_is_nil_jtrue'>
	<returnTypeC: #Oop>
	| r nilV |
	<var: #r type: #Oop>
	<var: #nilV type: #Oop>
	r := self vmStackPeek: 0.
	nilV := self vmNil.
	(r ~= nilV and: [ self unlikely: (self spur64IsForwarded: r) ]) ifTrue: [
		^ self vmColdGeneric ].
	self vmStackFlush.
	^ self vmBranchCondI1: (self boolToU32: r = nilV)
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedEqJfalse [
	<llvmirHandler: 'bc_fused_eq_jfalse'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #= invert: 1
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedEqJtrue [
	<llvmirHandler: 'bc_fused_eq_jtrue'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #= invert: 0
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedGeJfalse [
	<llvmirHandler: 'bc_fused_ge_jfalse'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #>= invert: 1
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedGeJtrue [
	<llvmirHandler: 'bc_fused_ge_jtrue'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #>= invert: 0
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedGtJfalse [
	<llvmirHandler: 'bc_fused_gt_jfalse'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #> invert: 1
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedGtJtrue [
	<llvmirHandler: 'bc_fused_gt_jtrue'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #> invert: 0
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedIdentJfalse [
	<llvmirHandler: 'bc_fused_ident_jfalse'>
	<returnTypeC: #Oop>
	^ self fusedIdentityCompare: #~=
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedIdentJtrue [
	<llvmirHandler: 'bc_fused_ident_jtrue'>
	<returnTypeC: #Oop>
	^ self fusedIdentityCompare: #=
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedIsNilJfalse [
	<llvmirHandler: 'bc_fused_is_nil_jfalse'>
	<returnTypeC: #Oop>
	| r nilV |
	<var: #r type: #Oop>
	<var: #nilV type: #Oop>
	r := self vmStackPeek: 0.
	nilV := self vmNil.
	(r ~= nilV and: [ self unlikely: (self spur64IsForwarded: r) ]) ifTrue: [
		^ self vmColdGeneric ].
	self vmStackDrop: 1.
	^ self vmBranchCondI1: (self boolToU32: r ~= nilV)
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedIsNilJtrue [
	<llvmirHandler: 'bc_fused_is_nil_jtrue'>
	<returnTypeC: #Oop>
	| r nilV |
	<var: #r type: #Oop>
	<var: #nilV type: #Oop>
	r := self vmStackPeek: 0.
	nilV := self vmNil.
	(r ~= nilV and: [ self unlikely: (self spur64IsForwarded: r) ]) ifTrue: [
		^ self vmColdGeneric ].
	self vmStackDrop: 1.
	^ self vmBranchCondI1: (self boolToU32: r = nilV)
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedLeImmJfalse [
	<llvmirHandler: 'bc_fused_le_imm_jfalse'>
	<returnTypeC: #Oop>
	| r rhs |
	<var: #r type: #Oop>
	<var: #rhs type: #Oop>
	r := self vmStackPeek: 0.
	(self likely: (r bitAnd: 1) ~= 0) ifTrue: [
		rhs := self oop: (self i64: self vmImmI32).
		self vmStackDrop: 1.
		^ self vmBranchCondI1: (self boolToU32: r > rhs) ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedLeJfalse [
	<llvmirHandler: 'bc_fused_le_jfalse'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #<= invert: 1
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedLeJtrue [
	<llvmirHandler: 'bc_fused_le_jtrue'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #<= invert: 0
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedLeTempJfalse [
	<llvmirHandler: 'bc_fused_le_temp_jfalse'>
	<returnTypeC: #Oop>
	| r a |
	<var: #r type: #Oop>
	<var: #a type: #Oop>
	r := self vmStackPeek: 0.
	a := self vmGetTempFpOff: self vmImmI32.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		self vmStackDrop: 1.
		^ self vmBranchCondI1: (self boolToU32: r > a) ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedLtImmJfalse [
	<llvmirHandler: 'bc_fused_lt_imm_jfalse'>
	<returnTypeC: #Oop>
	| r rhs |
	<var: #r type: #Oop>
	<var: #rhs type: #Oop>
	r := self vmStackPeek: 0.
	(self likely: (r bitAnd: 1) ~= 0) ifTrue: [
		rhs := self oop: (self i64: self vmImmI32).
		self vmStackDrop: 1.
		^ self vmBranchCondI1: (self boolToU32: r >= rhs) ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedLtJfalse [
	<llvmirHandler: 'bc_fused_lt_jfalse'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #< invert: 1
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedLtJtrue [
	<llvmirHandler: 'bc_fused_lt_jtrue'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #< invert: 0
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedLtTempJfalse [
	<llvmirHandler: 'bc_fused_lt_temp_jfalse'>
	<returnTypeC: #Oop>
	| r a |
	<var: #r type: #Oop>
	<var: #a type: #Oop>
	r := self vmStackPeek: 0.
	a := self vmGetTempFpOff: self vmImmI32.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		self vmStackDrop: 1.
		^ self vmBranchCondI1: (self boolToU32: r >= a) ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedNeJfalse [
	<llvmirHandler: 'bc_fused_ne_jfalse'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #~= invert: 1
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedNeJtrue [
	<llvmirHandler: 'bc_fused_ne_jtrue'>
	<returnTypeC: #Oop>
	^ self fusedCompare: #~= invert: 0
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedNotIdentJfalse [
	<llvmirHandler: 'bc_fused_not_ident_jfalse'>
	<returnTypeC: #Oop>
	^ self fusedIdentityCompare: #=
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedNotIdentJtrue [
	<llvmirHandler: 'bc_fused_not_ident_jtrue'>
	<returnTypeC: #Oop>
	^ self fusedIdentityCompare: #~=
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedPushIvarRetTop [
	<llvmirHandler: 'bc_fused_push_ivar_ret_top'>
	<returnTypeC: #Oop>
	| byteOff rcvr v |
	<var: #byteOff type: #int64_t>
	<var: #rcvr type: #Oop>
	<var: #v type: #Oop>
	byteOff := self vmImmI32.
	rcvr := self vmGetReceiver.
	(byteOff <= 24 and: [ self unlikely: ((self vmMemLdw: rcvr off: 0) bitAnd: SPUR_CLASS_INDEX_MASK) = SPUR_CLASS_CONTEXT_IDX ]) ifTrue: [
		^ self vmColdGeneric ].
	v := self oop: (self vmMemLdq: rcvr off: byteOff).
	^ self vmReturnMethod: v
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedPushRcvrSendPic0 [
	<llvmirHandler: 'bc_fused_push_rcvr_send_pic_0'>
	<returnTypeC: #Oop>
	self vmStackPush: self vmGetReceiver.
	^ self vmSendPic: 0
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedPushTempRetTop [
	<llvmirHandler: 'bc_fused_push_temp_ret_top'>
	<returnTypeC: #Oop>
	| v |
	<var: #v type: #Oop>
	v := self vmGetTempFpOff: self vmImmI32.
	^ self vmReturnMethod: v
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedPushTempSendPic0 [
	<llvmirHandler: 'bc_fused_push_temp_send_pic_0'>
	<returnTypeC: #Oop>
	self vmStackPush: (self vmGetTempFpOff: self vmImmI32).
	^ self vmSendPic: 0
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedSub1TempStore [
	<llvmirHandler: 'bc_fused_sub1_temp_store'>
	<returnTypeC: #Oop>
	| v s |
	<var: #v type: #Oop>
	<var: #s type: #Oop>
	v := self vmGetTempFpOff: self vmImmI32.
	(self likely: (v bitAnd: 1) ~= 0) ifTrue: [
		(self likely: (self add: v with: (self oop: -8) overflowInto: (self addressOf: s put: [ :val | s := val ])) not) ifTrue: [
			self vmSetTempFpOff: self vmImmI321 val: s.
			^ self vmDispatchNext: 0 ] ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - fused' }
LLVMIRBytecodes >> bcFusedSubTemp [
	<llvmirHandler: 'bc_fused_sub_temp'>
	<returnTypeC: #Oop>
	| r a s |
	<var: #r type: #Oop>
	<var: #a type: #Oop>
	<var: #s type: #Oop>
	r := self vmStackPeek: 0.
	a := self vmGetTempFpOff: self vmImmI32.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		(self likely: (self sub: r with: (self oop: (self subU64: (self uoop: a) by: (self u64Const: 1))) overflowInto: (self addressOf: s put: [ :val | s := val ])) not) ifTrue: [
			self vmStackReplaceTop: s.
			^ self vmDispatchNext: 0 ] ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitColdFallback [
	<llvmirHandler: 'bc_jit_cold_fallback'>
	<returnTypeC: #Oop>
	^ self vmColdGeneric
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitFlushTos [
	<llvmirHandler: 'bc_jit_flush_tos'>
	<returnTypeC: #Oop>
	self vmStackFlush.
	^ self vmDispatchNext: 0
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitJumpBack [
	<llvmirHandler: 'bc_jit_jump_back'>
	<returnTypeC: #Oop>
	^ self vmBranchBackRel: 0 byteLen: 0
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitJumpFwd [
	<llvmirHandler: 'bc_jit_jump_fwd'>
	<returnTypeC: #Oop>
	^ self vmBranchRel: 0 byteLen: 0
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitPopStoreTempFp [
	<llvmirHandler: 'bc_jit_pop_store_temp_fp'>
	<returnTypeC: #Oop>
	| v |
	<var: #v type: #Oop>
	v := self vmStackPeek: 0.
	self vmSetTempFpOff: self vmImmI32 val: v.
	self vmStackDrop: 1.
	^ self vmDispatchNext: 0
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitPushSmiImm [
	<llvmirHandler: 'bc_jit_push_smi_imm'>
	<returnTypeC: #Oop>
	self vmStackPush: (self oop: (self i64: self vmImmI32)).
	^ self vmDispatchNext: 0
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitPushTempFp [
	<llvmirHandler: 'bc_jit_push_temp_fp'>
	<returnTypeC: #Oop>
	self vmStackPush: (self vmGetTempFpOff: self vmImmI32).
	^ self vmDispatchNext: 0
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitSendPic0 [
	<llvmirHandler: 'bc_jit_send_pic_0'>
	<returnTypeC: #Oop>
	^ self vmSendPic: 0
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitSendPic1 [
	<llvmirHandler: 'bc_jit_send_pic_1'>
	<returnTypeC: #Oop>
	^ self vmSendPic: 1
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitSendPic2 [
	<llvmirHandler: 'bc_jit_send_pic_2'>
	<returnTypeC: #Oop>
	^ self vmSendPic: 2
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitSendPicN [
	<llvmirHandler: 'bc_jit_send_pic_n'>
	<returnTypeC: #Oop>
	^ self vmSendPic: (self vmImmU8: 1)
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitSendPicSpecial0 [
	<llvmirHandler: 'bc_jit_send_pic_special_0'>
	<returnTypeC: #Oop>
	^ self vmSendPicSpecial: 0
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitSendPicSpecial1 [
	<llvmirHandler: 'bc_jit_send_pic_special_1'>
	<returnTypeC: #Oop>
	^ self vmSendPicSpecial: 1
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitSendPicSpecial2 [
	<llvmirHandler: 'bc_jit_send_pic_special_2'>
	<returnTypeC: #Oop>
	^ self vmSendPicSpecial: 2
]

{ #category : 'bytecodes - jit helpers' }
LLVMIRBytecodes >> bcJitStoreTempFp [
	<llvmirHandler: 'bc_jit_store_temp_fp'>
	<returnTypeC: #Oop>
	| v |
	<var: #v type: #Oop>
	v := self vmStackPeek: 0.
	self vmSetTempFpOff: self vmImmI32 val: v.
	^ self vmDispatchNext: 0
]

{ #category : 'bytecodes - jumps and stores' }
LLVMIRBytecodes >> bcJumpFalseShort [
	<llvmirHandler: 'bc_jump_false_short'>
	<returnTypeC: #Oop>
	| b |
	<var: #b type: #Oop>
	b := self vmStackPeek: 0.
	^ self vmBranchIfFalse: b delta: (self i32: self vmImmSlot) + 1 byteLen: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcJumpFalseU8 [
	<llvmirHandler: 'bc_jump_false_u8'>
	<returnTypeC: #Oop>
	| b |
	<var: #b type: #Oop>
	b := self vmStackPeek: 0.
	^ self vmBranchIfFalse: b delta: (self i32: (self vmImmU8: 1)) byteLen: 2
]

{ #category : 'bytecodes - jumps and stores' }
LLVMIRBytecodes >> bcJumpShort [
	<llvmirHandler: 'bc_jump_short'>
	<returnTypeC: #Oop>
	^ self vmBranchRel: (self i32: self vmImmSlot) + 1 byteLen: 1
]

{ #category : 'bytecodes - jumps and stores' }
LLVMIRBytecodes >> bcJumpTrueShort [
	<llvmirHandler: 'bc_jump_true_short'>
	<returnTypeC: #Oop>
	| b |
	<var: #b type: #Oop>
	b := self vmStackPeek: 0.
	^ self vmBranchIfTrue: b delta: (self i32: self vmImmSlot) + 1 byteLen: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcJumpTrueU8 [
	<llvmirHandler: 'bc_jump_true_u8'>
	<returnTypeC: #Oop>
	| b |
	<var: #b type: #Oop>
	b := self vmStackPeek: 0.
	^ self vmBranchIfTrue: b delta: (self i32: (self vmImmU8: 1)) byteLen: 2
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcJumpU8 [
	<llvmirHandler: 'bc_jump_u8'>
	<returnTypeC: #Oop>
	^ self vmBranchRel: (self i32: (self vmImmU8: 1)) byteLen: 2
]

{ #category : 'bytecodes - jumps and stores' }
LLVMIRBytecodes >> bcPop [
	<llvmirHandler: 'bc_pop'>
	<returnTypeC: #Oop>
	self vmStackDrop: 1.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - jumps and stores' }
LLVMIRBytecodes >> bcPopStoreIvar [
	<llvmirHandler: 'bc_pop_store_ivar'>
	<returnTypeC: #Oop>
	| idx r v h |
	<var: #idx type: #uint32_t>
	<var: #r type: #Oop>
	<var: #v type: #Oop>
	<var: #h type: #uint32_t>
	idx := self vmImmSlot.
	r := self vmGetReceiver.
	v := self vmStackPeek: 0.
	h := self vmMemLdw: r off: 0.
	((self unlikely: (h bitAnd: SPUR_IMMUTABLE_BIT) ~= (self u32Const: 0))
		or: [ self unlikely: (self vmNeedsWriteBarrier: r headerLo: h val: v) ~= (self u32Const: 0) ]) ifTrue: [
		^ self vmColdGeneric ].
	self vmMemStq: r off: SPUR_BASE_HEADER_SIZE + ((self i64: idx) * 8) val: (self u64: v).
	self vmStackDrop: 1.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPopStoreIvarU8 [
	<llvmirHandler: 'bc_pop_store_ivar_u8'>
	<returnTypeC: #Oop>
	| idx r v h |
	<var: #idx type: #uint32_t>
	<var: #r type: #Oop>
	<var: #v type: #Oop>
	<var: #h type: #uint32_t>
	idx := self vmImmU8: 1.
	r := self vmGetReceiver.
	v := self vmStackPeek: 0.
	h := self vmMemLdw: r off: 0.
	(((self unlikely: (h bitAnd: SPUR_IMMUTABLE_BIT) ~= (self u32Const: 0))
		or: [ self unlikely: (h bitAnd: SPUR_CLASS_INDEX_MASK) = SPUR_CLASS_CONTEXT_IDX ])
		or: [ self unlikely: (self vmNeedsWriteBarrier: r headerLo: h val: v) ~= (self u32Const: 0) ]) ifTrue: [
		^ self vmColdGeneric ].
	self vmMemStq: r off: SPUR_BASE_HEADER_SIZE + ((self i64: idx) * 8) val: (self u64: v).
	self vmStackDrop: 1.
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPopStoreRemoteTemp [
	<llvmirHandler: 'bc_pop_store_remote_temp'>
	<returnTypeC: #Oop>
	| ri n tv v h |
	<var: #ri type: #uint32_t>
	<var: #n type: #uint32_t>
	<var: #tv type: #Oop>
	<var: #v type: #Oop>
	<var: #h type: #uint32_t>
	ri := self vmImmU8: 1.
	n := self vmImmU8: 2.
	tv := self vmGetTempDyn: n.
	v := self vmStackPeek: 0.
	h := self vmMemLdw: tv off: 0.
	(self unlikely: (self vmNeedsWriteBarrier: tv headerLo: h val: v) ~= (self u32Const: 0)) ifTrue: [
		^ self vmColdGeneric ].
	self vmMemStq: tv off: SPUR_BASE_HEADER_SIZE + ((self i64: ri) * 8) val: (self u64: v).
	self vmStackDrop: 1.
	^ self vmDispatchNext: 3
]

{ #category : 'bytecodes - jumps and stores' }
LLVMIRBytecodes >> bcPopStoreTemp [
	<llvmirHandler: 'bc_pop_store_temp'>
	<returnTypeC: #Oop>
	| idx v |
	<var: #idx type: #uint32_t>
	<var: #v type: #Oop>
	idx := self vmImmSlot.
	v := self vmStackPeek: 0.
	self vmSetTemp: idx val: v.
	self vmStackDrop: 1.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPopStoreTempU8 [
	<llvmirHandler: 'bc_pop_store_temp_u8'>
	<returnTypeC: #Oop>
	| idx v |
	<var: #idx type: #uint32_t>
	<var: #v type: #Oop>
	idx := self vmImmU8: 1.
	v := self vmStackPeek: 0.
	self vmSetTempDyn: idx val: v.
	self vmStackDrop: 1.
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPushCharU8 [
	<llvmirHandler: 'bc_push_char_u8'>
	<returnTypeC: #Oop>
	| imm |
	<var: #imm type: #uint32_t>
	imm := self vmImmU8: 1.
	self vmStackPush: (self charFrom: (self u64: imm)).
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushFalse [
	<llvmirHandler: 'bc_push_false'>
	<returnTypeC: #Oop>
	self vmStackPush: self vmFalse.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPushFullClosure [
	<llvmirHandler: 'bc_push_full_closure'>
	<returnTypeC: #Oop>
	| litIdx b nc n bytes cb ctx obj cbHd numArgs elem |
	<var: #litIdx type: #uint32_t>
	<var: #b type: #uint32_t>
	<var: #nc type: #uint32_t>
	<var: #n type: #uint32_t>
	<var: #bytes type: #uint64_t>
	<var: #cb type: #Oop>
	<var: #ctx type: #Oop>
	<var: #obj type: #Oop>
	<var: #cbHd type: #uint64_t>
	<var: #numArgs type: #uint64_t>
	<var: #i type: #uint32_t>
	<var: #elem type: #Oop>
	litIdx := self vmImmU8: 1.
	b := self vmImmU8: 2.
	nc := b bitAnd: (self u32Const: 63).
	n := nc + (self u32Const: 4).
	bytes := (self u64Const: 8) + ((self u64: n) * (self u64Const: 8)).
	cb := self vmReadLiteral: litIdx.
	(self unlikely: ((self oopIsPtr: cb) not or: [ ((self vmMemLdw: cb off: 0) bitAnd: SPUR_FWD_MASK) = (self u32Const: 0) ])) ifTrue: [
		^ self vmColdGeneric ].
	self vmStackFlush.
	(b bitAnd: (self u32Const: 64)) ~= (self u32Const: 0)
		ifTrue: [ ctx := self vmNil ]
		ifFalse: [
			self vmFrameHasContext ~= (self u32Const: 0)
				ifTrue: [ ctx := self vmFrameContext ]
				ifFalse: [
					"Marry frame first (with SP above copied values), then re-execute bytecode 249"
					^ self vmColdMarryForClosure: nc ] ].
	obj := self vmAllocEdenTry: bytes headroom: (self u64Const: 64) * (self u64Const: 8).
	(self unlikely: obj = 0) ifTrue: [
		^ self vmColdGeneric ].
	self vmMemStq: obj off: 0 val: (((self shl: (self u64: n) by: SPUR_NUM_SLOTS_SHIFT) bitOr: (self shl: (self u64Const: 3) by: SPUR_FORMAT_SHIFT)) bitOr: SPUR_CLASS_FULL_CLOSURE_IDX).
	self vmMemStq: obj off: 8 val: (self u64: ctx).
	self vmMemStq: obj off: 16 val: (self u64: cb).
	cbHd := self vmMemLdq: cb off: 8.
	numArgs := (self lshr: cbHd by: SPUR_METHOD_ARG_SHIFT) bitAnd: (self u64Const: 15).
	self vmMemStq: obj off: 24 val: ((self shl: numArgs by: 3) bitOr: SPUR_SMI_TAG).
	(b bitAnd: (self u32Const: 128)) ~= (self u32Const: 0)
		ifTrue: [
			"Receiver is on stack below copied values"
			0 to: nc do: [ :i |
				elem := self vmStackPeekDyn: nc - i.
				self vmMemStq: obj off: 32 + ((self i64: i) * 8) val: (self u64: elem) ].
			self vmStackDropDyn: nc + (self u32Const: 1) ]
		ifFalse: [
			self vmMemStq: obj off: 32 val: (self u64: self vmGetReceiver).
			0 to: nc - 1 do: [ :i |
				elem := self vmStackPeekDyn: (nc - (self u32Const: 1)) - i.
				self vmMemStq: obj off: 40 + ((self i64: i) * 8) val: (self u64: elem) ].
			self vmStackDropDyn: nc ].
	self vmStackPush: obj.
	^ self vmDispatchNext: 3
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPushIntU8 [
	<llvmirHandler: 'bc_push_int_u8'>
	<returnTypeC: #Oop>
	| imm |
	<var: #imm type: #uint32_t>
	imm := self vmImmU8: 1.
	self vmStackPush: (self smiFrom: (self i64: imm)).
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushIvar [
	<llvmirHandler: 'bc_push_ivar'>
	<returnTypeC: #Oop>
	| idx rcvr |
	<var: #idx type: #uint32_t>
	<var: #rcvr type: #Oop>
	idx := self vmImmSlot.
	rcvr := self vmGetReceiver.
	self vmStackPush: (self oop: (self vmMemLdq: rcvr off: SPUR_BASE_HEADER_SIZE + ((self i64: idx) * 8))).
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPushIvarU8 [
	<llvmirHandler: 'bc_push_ivar_u8'>
	<returnTypeC: #Oop>
	| idx r |
	<var: #idx type: #uint32_t>
	<var: #r type: #Oop>
	idx := self vmImmU8: 1.
	r := self vmGetReceiver.
	((self unlikely: ((self vmMemLdw: r off: 0) bitAnd: SPUR_CLASS_INDEX_MASK) = SPUR_CLASS_CONTEXT_IDX)
		and: [ idx <= (self u32Const: 2) ]) ifTrue: [
		^ self vmColdContextIvar: idx ].
	self vmStackPush: (self oop: (self vmMemLdq: r off: SPUR_BASE_HEADER_SIZE + ((self i64: idx) * 8))).
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushLit [
	<llvmirHandler: 'bc_push_lit'>
	<returnTypeC: #Oop>
	| idx |
	<var: #idx type: #uint32_t>
	idx := self vmImmSlot.
	self vmStackPush: (self vmReadLiteral: idx).
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPushLitU8 [
	<llvmirHandler: 'bc_push_lit_u8'>
	<returnTypeC: #Oop>
	| idx |
	<var: #idx type: #uint32_t>
	idx := self vmImmU8: 1.
	self vmStackPush: (self vmReadLiteral: idx).
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushLitVar [
	<llvmirHandler: 'bc_push_lit_var'>
	<returnTypeC: #Oop>
	| idx lv |
	<var: #idx type: #uint32_t>
	<var: #lv type: #Oop>
	idx := self vmImmSlot.
	lv := self vmReadLiteral: idx.
	(self unlikely: ((self oopIsPtr: lv) not or: [ ((self vmMemLdw: lv off: 0) bitAnd: SPUR_FWD_MASK) = (self u32Const: 0) ])) ifTrue: [
		^ self vmColdGeneric ].
	self vmStackPush: (self oop: (self vmMemLdq: lv off: 16)). "Association value = slot 1 -> +16"
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPushLitVarU8 [
	<llvmirHandler: 'bc_push_lit_var_u8'>
	<returnTypeC: #Oop>
	| idx lv |
	<var: #idx type: #uint32_t>
	<var: #lv type: #Oop>
	idx := self vmImmU8: 1.
	lv := self vmReadLiteral: idx.
	(self unlikely: ((self oopIsPtr: lv) not or: [ ((self vmMemLdw: lv off: 0) bitAnd: SPUR_FWD_MASK) = (self u32Const: 0) ])) ifTrue: [
		^ self vmColdGeneric ].
	self vmStackPush: (self oop: (self vmMemLdq: lv off: 16)).
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPushNewArray [
	<llvmirHandler: 'bc_push_new_array'>
	<returnTypeC: #Oop>
	| n k bytes obj elem nilVal |
	<var: #n type: #uint32_t>
	<var: #k type: #uint32_t>
	<var: #bytes type: #uint64_t>
	<var: #obj type: #Oop>
	<var: #i type: #uint32_t>
	<var: #j type: #uint32_t>
	<var: #elem type: #Oop>
	<var: #nilVal type: #Oop>
	n := self vmImmU8: 1.
	k := n bitAnd: (self u32Const: 127).
	bytes := (self u64Const: 8) + ((self u64: (k ~= (self u32Const: 0) ifTrue: [ k ] ifFalse: [ self u32Const: 1 ])) * (self u64Const: 8)).
	self vmStackFlush.
	obj := self vmAllocEdenTry: bytes headroom: (self u64Const: 0).
	(self unlikely: obj = 0) ifTrue: [
		^ self vmColdGeneric ].
	self vmMemStq: obj off: 0 val: (((self shl: (self u64: k) by: SPUR_NUM_SLOTS_SHIFT) bitOr: (self shl: (self u64Const: 2) by: SPUR_FORMAT_SHIFT)) bitOr: SPUR_CLASS_ARRAY_IDX).
	n > (self u32Const: 127)
		ifTrue: [
			0 to: k - 1 do: [ :i |
				elem := self vmStackPeekDyn: (k - (self u32Const: 1)) - i.
				self vmMemStq: obj off: SPUR_BASE_HEADER_SIZE + ((self i64: i) * 8) val: (self u64: elem) ].
			self vmStackDropDyn: k ]
		ifFalse: [
			nilVal := self vmNil.
			0 to: k - 1 do: [ :j |
				self vmMemStq: obj off: SPUR_BASE_HEADER_SIZE + ((self i64: j) * 8) val: (self u64: nilVal) ] ].
	self vmStackPush: obj.
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushNil [
	<llvmirHandler: 'bc_push_nil'>
	<returnTypeC: #Oop>
	| nb r |
	<var: #nb type: #uint32_t>
	<var: #r type: #Oop>
	nb := self vmPeekNextOp.
	nb = (self u32Const: 216) ifTrue: [
		"Dead pushNil; pop -> skip both!"
		^ self vmDispatchNext: 2 ].
	(nb = (self u32Const: 118) and: [ self vmHasTos ~= (self u32Const: 0) ]) ifTrue: [
		"Fused pushNil; == (+ cmp_branch_or_push!)"
		r := self vmStackPeek: 0.
		r = self vmNil ifTrue: [
			self vmStackDrop: 1.
			^ self vmCmpBranchOrPush: (self u32Const: 1) byteLen: 2 ].
		(self likely: (self spur64IsForwarded: r) not) ifTrue: [
			self vmStackDrop: 1.
			^ self vmCmpBranchOrPush: (self u32Const: 0) byteLen: 2 ] ].
	self vmStackPush: self vmNil.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushOne [
	<llvmirHandler: 'bc_push_one'>
	<returnTypeC: #Oop>
	| fop v res delta |
	<var: #fop type: #uint32_t>
	<var: #v type: #Oop>
	<var: #res type: #Oop>
	<var: #delta type: #Oop>
	"Fused pushOne + add/sub superinstruction when TOS is cached and next byte is 96 (+) or 97 (-)"
	fop := self vmTryFusePushOneAdd.
	fop ~= (self u32Const: 0) ifTrue: [
		v := self vmStackPeek: 0.
		(self likely: (v bitAnd: 1) ~= 0) ifTrue: [
			delta := fop = (self u32Const: 96) ifTrue: [ self oop: 8 ] ifFalse: [ self oop: -8 ].
			(self likely: (self add: v with: delta overflowInto: (self addressOf: res put: [ :val | res := val ])) not) ifTrue: [
				self vmStackReplaceTop: res.
				^ self vmDispatchNext: 2 ] ] ].
	self vmStackPush: (self smiFrom: 1).
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushRcvr [
	<llvmirHandler: 'bc_push_rcvr'>
	<returnTypeC: #Oop>
	self vmStackPush: self vmGetReceiver.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPushRemoteTemp [
	<llvmirHandler: 'bc_push_remote_temp'>
	<returnTypeC: #Oop>
	| ri n tv |
	<var: #ri type: #uint32_t>
	<var: #n type: #uint32_t>
	<var: #tv type: #Oop>
	ri := self vmImmU8: 1.
	n := self vmImmU8: 2.
	tv := self vmGetTempDyn: n.
	self vmStackPush: (self oop: (self vmMemLdq: tv off: SPUR_BASE_HEADER_SIZE + ((self i64: ri) * 8))).
	^ self vmDispatchNext: 3
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushTemp [
	<llvmirHandler: 'bc_push_temp'>
	<returnTypeC: #Oop>
	| idx |
	<var: #idx type: #uint32_t>
	idx := self vmImmSlot.
	self vmStackPush: (self vmGetTemp: idx).
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcPushTempU8 [
	<llvmirHandler: 'bc_push_temp_u8'>
	<returnTypeC: #Oop>
	| idx |
	<var: #idx type: #uint32_t>
	idx := self vmImmU8: 1.
	self vmStackPush: (self vmGetTempDyn: idx).
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushThisContext [
	<llvmirHandler: 'bc_push_this_context'>
	<returnTypeC: #Oop>
	self vmFrameHasContext ~= (self u32Const: 0) ifTrue: [
		self vmStackPush: self vmFrameContext.
		^ self vmDispatchNext: 1 ].
	^ self vmColdMarryThisContext
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushTrue [
	<llvmirHandler: 'bc_push_true'>
	<returnTypeC: #Oop>
	self vmStackPush: self vmTrue.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - pushes' }
LLVMIRBytecodes >> bcPushZero [
	<llvmirHandler: 'bc_push_zero'>
	<returnTypeC: #Oop>
	self vmStackPush: (self smiFrom: 0).
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - returns' }
LLVMIRBytecodes >> bcReturnFalse [
	<llvmirHandler: 'bc_return_false'>
	<returnTypeC: #Oop>
	^ self vmReturnMethod: self vmFalse
]

{ #category : 'bytecodes - returns' }
LLVMIRBytecodes >> bcReturnNil [
	<llvmirHandler: 'bc_return_nil'>
	<returnTypeC: #Oop>
	^ self vmReturnMethod: self vmNil
]

{ #category : 'bytecodes - returns' }
LLVMIRBytecodes >> bcReturnNilBlock [
	<llvmirHandler: 'bc_return_nil_block'>
	<returnTypeC: #Oop>
	^ self vmReturnBlock: self vmNil
]

{ #category : 'bytecodes - returns' }
LLVMIRBytecodes >> bcReturnRcvr [
	<llvmirHandler: 'bc_return_rcvr'>
	<returnTypeC: #Oop>
	^ self vmReturnMethod: self vmGetReceiver
]

{ #category : 'bytecodes - returns' }
LLVMIRBytecodes >> bcReturnTop [
	<llvmirHandler: 'bc_return_top'>
	<returnTypeC: #Oop>
	| v |
	<var: #v type: #Oop>
	v := self vmStackPeek: 0.
	^ self vmReturnMethod: v
]

{ #category : 'bytecodes - returns' }
LLVMIRBytecodes >> bcReturnTopBlock [
	<llvmirHandler: 'bc_return_top_block'>
	<returnTypeC: #Oop>
	| v |
	<var: #v type: #Oop>
	v := self vmStackPeek: 0.
	^ self vmReturnBlock: v
]

{ #category : 'bytecodes - returns' }
LLVMIRBytecodes >> bcReturnTrue [
	<llvmirHandler: 'bc_return_true'>
	<returnTypeC: #Oop>
	^ self vmReturnMethod: self vmTrue
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendAdd [
	<llvmirHandler: 'bc_send_add'>
	<returnTypeC: #Oop>
	| a r s d |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	<var: #s type: #Oop>
	<var: #d type: #double>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		(self unlikely: (self add: r with: (self oop: (self subU64: (self uoop: a) by: (self u64Const: 1))) overflowInto: (self addressOf: s put: [ :val | s := val ]))) ifTrue: [
			^ self vmColdGeneric ].
		self vmStackDrop: 2.
		self vmStackPush: s.
		^ self vmDispatchNext: 1 ].
	((self oopIsSfloat: r) and: [ self oopIsSfloat: a ]) ifTrue: [
		d := (self spur64SfloatVal: r) + (self spur64SfloatVal: a).
		self vmStackDrop: 2.
		^ self spur64FinishFloat: d ].
	^ self vmColdArithMixed
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendAt [
	<llvmirHandler: 'bc_send_at'>
	<returnTypeC: #Oop>
	| ix r c i fmt v ff |
	<var: #ix type: #Oop>
	<var: #r type: #Oop>
	<var: #c type: #'uint64_t *'>
	<var: #i type: #uint64_t>
	<var: #fmt type: #uint64_t>
	<var: #v type: #Oop>
	<var: #ff type: #uint64_t>
	ix := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((self oopIsPtr: r) and: [ self oopIsSmi: ix ])) ifTrue: [
		c := self vmAtCacheEntry: r isPut: 0.
		(self likely: (self oop: (c at: 1)) = r) ifTrue: [ "AtCacheOop = 1"
			i := self subU64: (self u64: (self ashr: ix by: 3)) by: (self u64Const: 1).
			(self likely: i < (c at: 2)) ifTrue: [ "AtCacheSize = 2"
				fmt := c at: 3. "AtCacheFmt = 3"
				fmt <= (self u64Const: 4)
					ifTrue: [
						ff := c at: 4. "AtCacheFixedFields = 4"
						v := self oop: (self vmMemLdq: r off: SPUR_BASE_HEADER_SIZE + (self i64: (i + ff) * (self u64Const: 8))) ]
					ifFalse: [
						(fmt bitAnd: (self bitNotU64: (self u64Const: 7))) = (self u64Const: 16)
							ifTrue: [
								v := self smiFrom: (self i64: (self vmMemLdbu: r off: SPUR_BASE_HEADER_SIZE + (self i64: i))) ]
							ifFalse: [
								(fmt bitAnd: (self bitNotU64: (self u64Const: 7))) = (self u64Const: 48)
									ifTrue: [
										v := self charFrom: (self u64: (self vmMemLdbu: r off: SPUR_BASE_HEADER_SIZE + (self i64: i))) ]
									ifFalse: [ ^ self vmColdGeneric ] ] ].
				self vmStackDrop: 2.
				self vmStackPush: v.
				^ self vmDispatchNext: 1 ].
			^ self vmColdGeneric ] ].
	(self oopIsPtr: r) ifTrue: [
		^ self vmSendSelector: (self vmSpecialSelector: 16) nargs: 1 byteLen: 1 ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendAtPut [
	<llvmirHandler: 'bc_send_at_put'>
	<returnTypeC: #Oop>
	| v ix r h c i fmt ff |
	<var: #v type: #Oop>
	<var: #ix type: #Oop>
	<var: #r type: #Oop>
	<var: #h type: #uint32_t>
	<var: #c type: #'uint64_t *'>
	<var: #i type: #uint64_t>
	<var: #fmt type: #uint64_t>
	<var: #ff type: #uint64_t>
	v := self vmStackPeek: 0.
	ix := self vmStackPeek: 1.
	r := self vmStackPeek: 2.
	(self likely: ((self oopIsPtr: r) and: [ self oopIsSmi: ix ])) ifTrue: [
		h := self vmMemLdw: r off: 0.
		(self unlikely: (h bitAnd: SPUR_IMMUTABLE_BIT) ~= (self u32Const: 0)) ifTrue: [
			^ self vmColdGeneric ].
		c := self vmAtCacheEntry: r isPut: 1.
		(self likely: (self oop: (c at: 1)) = r) ifTrue: [
			i := self subU64: (self u64: (self ashr: ix by: 3)) by: (self u64Const: 1).
			(self likely: i < (c at: 2)) ifTrue: [
				fmt := c at: 3.
				fmt <= (self u64Const: 4)
					ifTrue: [
						(self unlikely: (self vmNeedsWriteBarrier: r headerLo: h val: v) ~= (self u32Const: 0)) ifTrue: [
							^ self vmColdGeneric ].
						ff := c at: 4.
						self vmMemStq: r off: SPUR_BASE_HEADER_SIZE + (self i64: (i + ff) * (self u64Const: 8)) val: (self u64: v) ]
					ifFalse: [
						(((fmt bitAnd: (self bitNotU64: (self u64Const: 7))) = (self u64Const: 16)
							and: [ self oopIsSmi: v ])
							and: [ (self u64: (self ashr: v by: 3)) < (self u64Const: 256) ])
							ifTrue: [
								self vmMemStb: r off: SPUR_BASE_HEADER_SIZE + (self i64: i) val: (self u32: (self ashr: v by: 3)) ]
							ifFalse: [
								(((fmt bitAnd: (self bitNotU64: (self u64Const: 7))) = (self u64Const: 48)
									and: [ self oopIsChar: v ])
									and: [ (self lshr: (self u64: v) by: 3) < (self u64Const: 256) ])
									ifTrue: [
										self vmMemStb: r off: SPUR_BASE_HEADER_SIZE + (self i64: i) val: (self u32: (self lshr: (self u64: v) by: 3)) ]
									ifFalse: [ ^ self vmColdGeneric ] ] ].
				self vmStackDrop: 3.
				self vmStackPush: v.
				^ self vmDispatchNext: 1 ].
			^ self vmColdGeneric ] ].
	(self oopIsPtr: r) ifTrue: [
		^ self vmSendSelector: (self vmSpecialSelector: 17) nargs: 2 byteLen: 1 ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendBitand [
	<llvmirHandler: 'bc_send_bitand'>
	<returnTypeC: #Oop>
	| a r |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		self vmStackDrop: 2.
		self vmStackPush: (r bitAnd: a).
		^ self vmDispatchNext: 1 ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendBitor [
	<llvmirHandler: 'bc_send_bitor'>
	<returnTypeC: #Oop>
	| a r |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		self vmStackDrop: 2.
		self vmStackPush: (r bitOr: a).
		^ self vmDispatchNext: 1 ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendBitshift [
	<llvmirHandler: 'bc_send_bitshift'>
	<returnTypeC: #Oop>
	| a r n v s |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	<var: #n type: #int64_t>
	<var: #v type: #int64_t>
	<var: #s type: #int64_t>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		n := self ashr: a by: 3.
		v := self ashr: r by: 3.
		n < 0
			ifTrue: [
				(self likely: n >= -61) ifTrue: [
					self vmStackDrop: 2.
					self vmStackPush: (self smiFrom: (self ashr: v by: n negated)).
					^ self vmDispatchNext: 1 ] ]
			ifFalse: [
				(self likely: n <= 60) ifTrue: [
					s := self i64: (self shl: (self u64: v) by: n).
					(self likely: ((self ashr: s by: n) = v and: [ (((self lshr: (self u64: s) by: 60) + (self u64Const: 1)) bitAnd: (self u64Const: 15)) <= (self u64Const: 1) ])) ifTrue: [
						self vmStackDrop: 2.
						self vmStackPush: (self smiFrom: s).
						^ self vmDispatchNext: 1 ] ] ] ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendClass [
	<llvmirHandler: 'bc_send_class'>
	<returnTypeC: #Oop>
	| r ci roots page cls |
	<var: #r type: #Oop>
	<var: #ci type: #uint32_t>
	<var: #roots type: #Oop>
	<var: #page type: #Oop>
	<var: #cls type: #Oop>
	r := self vmStackPeek: 0.
	ci := (self u32: r) bitAnd: (self u32Const: 7).
	ci = (self u32Const: 0) ifTrue: [
		ci := (self vmMemLdw: r off: 0) bitAnd: SPUR_CLASS_INDEX_MASK ].
	(self unlikely: ci = SPUR_FWD_PUN) ifTrue: [
		^ self vmColdGeneric ].
	roots := self vmHiddenRoots.
	page := self oop: (self vmMemLdq: roots off: SPUR_BASE_HEADER_SIZE + ((self i64: (self lshr: ci by: SPUR_CLASS_TABLE_MAJOR_SHIFT)) * 8)).
	cls := self oop: (self vmMemLdq: page off: SPUR_BASE_HEADER_SIZE + ((self i64: (ci bitAnd: SPUR_CLASS_TABLE_MINOR_MASK)) * 8)).
	self vmStackDrop: 1.
	self vmStackPush: cls.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendDiv [
	<llvmirHandler: 'bc_send_div'>
	<returnTypeC: #Oop>
	| a r n d q fd |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	<var: #n type: #uint32_t>
	<var: #d type: #uint32_t>
	<var: #q type: #uint32_t>
	<var: #fd type: #double>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	((r bitAnd: a) bitAnd: 1) ~= 0 ifTrue: [
		((a > 1 and: [ r > 0 ]) and: [ (self lshr: (self u64: (r bitOr: a)) by: 35) = (self u64Const: 0) ]) ifTrue: [
			n := self u32: (self ashr: r by: 3).
			d := self u32: (self ashr: a by: 3).
			q := self udiv: n by: d.
			q * d = n ifTrue: [
				self vmStackDrop: 2.
				self vmStackPush: (self smiFrom: (self i64: q)).
				^ self vmDispatchNext: 1 ] ].
		^ self vmColdGeneric ].
	(((self oopIsSfloat: r) and: [ self oopIsSfloat: a ]) and: [ (self uoop: a) > (self u64Const: 15) ]) ifTrue: [
		fd := self fdiv: (self spur64SfloatVal: r) by: (self spur64SfloatVal: a).
		self vmStackDrop: 2.
		^ self spur64FinishFloat: fd ].
	^ self vmColdArithMixed
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendEq [
	<llvmirHandler: 'bc_send_eq'>
	<returnTypeC: #Oop>
	^ self sendCompare: #=
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcSendExt [
	<llvmirHandler: 'bc_send_ext'>
	<returnTypeC: #Oop>
	| b |
	<var: #b type: #uint32_t>
	b := self vmImmU8: 1.
	^ self vmSendSelector: (self vmReadLiteral: (self lshr: b by: 3)) nargs: (b bitAnd: (self u32Const: 7)) byteLen: 2
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendGe [
	<llvmirHandler: 'bc_send_ge'>
	<returnTypeC: #Oop>
	^ self sendCompare: #>=
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendGt [
	<llvmirHandler: 'bc_send_gt'>
	<returnTypeC: #Oop>
	^ self sendCompare: #>
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendIdentical [
	<llvmirHandler: 'bc_send_identical'>
	<returnTypeC: #Oop>
	^ self sendIdentityCompare: #=
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendIntdiv [
	<llvmirHandler: 'bc_send_intdiv'>
	<returnTypeC: #Oop>
	| a r q |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	<var: #q type: #uint64_t>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((((r bitAnd: a) bitAnd: 1) ~= 0 and: [ a > 1 ]) and: [ r > 0 ])) ifTrue: [
		q := (self lshr: (self u64: (r bitOr: a)) by: 35) ~= (self u64Const: 0)
			ifTrue: [ self udiv: (self u64: (self ashr: r by: 3)) by: (self u64: (self ashr: a by: 3)) ]
			ifFalse: [ self u64: (self udiv: (self u32: (self ashr: r by: 3)) by: (self u32: (self ashr: a by: 3))) ].
		self vmStackDrop: 2.
		self vmStackPush: (self oop: ((self shl: q by: 3) bitOr: SPUR_SMI_TAG)).
		^ self vmDispatchNext: 1 ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendLe [
	<llvmirHandler: 'bc_send_le'>
	<returnTypeC: #Oop>
	^ self sendCompare: #<=
]

{ #category : 'bytecodes - literal sends' }
LLVMIRBytecodes >> bcSendLit0 [
	<llvmirHandler: 'bc_send_lit_0'>
	<returnTypeC: #Oop>
	^ self vmSendSelector: (self vmReadLiteral: self vmImmSlot) nargs: 0 byteLen: 1
]

{ #category : 'bytecodes - literal sends' }
LLVMIRBytecodes >> bcSendLit1 [
	<llvmirHandler: 'bc_send_lit_1'>
	<returnTypeC: #Oop>
	^ self vmSendSelector: (self vmReadLiteral: self vmImmSlot) nargs: 1 byteLen: 1
]

{ #category : 'bytecodes - literal sends' }
LLVMIRBytecodes >> bcSendLit2 [
	<llvmirHandler: 'bc_send_lit_2'>
	<returnTypeC: #Oop>
	^ self vmSendSelector: (self vmReadLiteral: self vmImmSlot) nargs: 2 byteLen: 1
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendLt [
	<llvmirHandler: 'bc_send_lt'>
	<returnTypeC: #Oop>
	^ self sendCompare: #<
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendMakePoint [
	<llvmirHandler: 'bc_send_make_point'>
	<returnTypeC: #Oop>
	| y x phdr pt |
	<var: #y type: #Oop>
	<var: #x type: #Oop>
	<var: #phdr type: #uint64_t>
	<var: #pt type: #Oop>
	y := self vmStackPeek: 0.
	x := self vmStackPeek: 1.
	(self unlikely: ((self spur64IsPointCoord: x) not or: [ (self spur64IsPointCoord: y) not ])) ifTrue: [
		^ self vmSendSelector: (self vmSpecialSelector: 11) nargs: 1 byteLen: 1 ].
	phdr := self vmPointHeader.
	(self unlikely: phdr = (self u64Const: 0)) ifTrue: [
		^ self vmColdGeneric ].
	pt := self vmAllocEdenTry: (self u64Const: 24) headroom: (self u64Const: 0).
	(self unlikely: pt = 0) ifTrue: [
		^ self vmColdGeneric ].
	self vmMemStq: pt off: 0 val: phdr.
	self vmMemStq: pt off: 8 val: (self u64: x).
	self vmMemStq: pt off: 16 val: (self u64: y).
	self vmStackDrop: 1.
	self vmStackReplaceTop: pt.
	^ self vmDispatchNext: 1
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendMod [
	<llvmirHandler: 'bc_send_mod'>
	<returnTypeC: #Oop>
	| a r m |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	<var: #m type: #uint64_t>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((((r bitAnd: a) bitAnd: 1) ~= 0 and: [ a > 1 ]) and: [ r > 0 ])) ifTrue: [
		m := (self lshr: (self u64: (r bitOr: a)) by: 35) ~= (self u64Const: 0)
			ifTrue: [ self umod: (self u64: (self ashr: r by: 3)) by: (self u64: (self ashr: a by: 3)) ]
			ifFalse: [ self u64: (self umod: (self u32: (self ashr: r by: 3)) by: (self u32: (self ashr: a by: 3))) ].
		self vmStackDrop: 2.
		self vmStackPush: (self oop: ((self shl: m by: 3) bitOr: SPUR_SMI_TAG)).
		^ self vmDispatchNext: 1 ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendMul [
	<llvmirHandler: 'bc_send_mul'>
	<returnTypeC: #Oop>
	| a r rv av prod d |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	<var: #rv type: #int64_t>
	<var: #av type: #int64_t>
	<var: #prod type: #int64_t>
	<var: #d type: #double>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		rv := self ashr: r by: 3.
		av := self ashr: a by: 3.
		(self likely: ((self i64: (self i32: rv)) = rv and: [ (self i64: (self i32: av)) = av ])) ifTrue: [
			prod := rv * av.
			(self likely: ((((self lshr: (self u64: prod) by: 60) + (self u64Const: 1)) bitAnd: (self u64Const: 15)) <= (self u64Const: 1))) ifTrue: [
				self vmStackDrop: 2.
				self vmStackPush: (self smiFrom: prod).
				^ self vmDispatchNext: 1 ] ].
		^ self vmColdGeneric ].
	((self oopIsSfloat: r) and: [ self oopIsSfloat: a ]) ifTrue: [
		d := (self spur64SfloatVal: r) * (self spur64SfloatVal: a).
		self vmStackDrop: 2.
		^ self spur64FinishFloat: d ].
	^ self vmColdArithMixed
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendNe [
	<llvmirHandler: 'bc_send_ne'>
	<returnTypeC: #Oop>
	^ self sendCompare: #~=
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendNotIdentical [
	<llvmirHandler: 'bc_send_not_identical'>
	<returnTypeC: #Oop>
	^ self sendIdentityCompare: #~=
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendPointX [
	<llvmirHandler: 'bc_send_point_x'>
	<returnTypeC: #Oop>
	| r phdr |
	<var: #r type: #Oop>
	<var: #phdr type: #uint64_t>
	r := self vmStackPeek: 0.
	phdr := self vmPointHeader.
	(self likely: (((self oopIsPtr: r) and: [ phdr ~= (self u64Const: 0) ])
		and: [ ((self vmMemLdw: r off: 0) bitAnd: SPUR_CLASS_INDEX_MASK) = ((self u32: phdr) bitAnd: SPUR_CLASS_INDEX_MASK) ])) ifTrue: [
		self vmStackReplaceTop: (self oop: (self vmMemLdq: r off: 8)).
		^ self vmDispatchNext: 1 ].
	^ self vmSendSelector: (self vmSpecialSelector: 30) nargs: 0 byteLen: 1
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendPointY [
	<llvmirHandler: 'bc_send_point_y'>
	<returnTypeC: #Oop>
	| r phdr |
	<var: #r type: #Oop>
	<var: #phdr type: #uint64_t>
	r := self vmStackPeek: 0.
	phdr := self vmPointHeader.
	(self likely: (((self oopIsPtr: r) and: [ phdr ~= (self u64Const: 0) ])
		and: [ ((self vmMemLdw: r off: 0) bitAnd: SPUR_CLASS_INDEX_MASK) = ((self u32: phdr) bitAnd: SPUR_CLASS_INDEX_MASK) ])) ifTrue: [
		self vmStackReplaceTop: (self oop: (self vmMemLdq: r off: 16)).
		^ self vmDispatchNext: 1 ].
	^ self vmSendSelector: (self vmSpecialSelector: 31) nargs: 0 byteLen: 1
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendSize [
	<llvmirHandler: 'bc_send_size'>
	<returnTypeC: #Oop>
	| r h ci n bytes |
	<var: #r type: #Oop>
	<var: #h type: #uint32_t>
	<var: #ci type: #uint32_t>
	<var: #n type: #uint64_t>
	<var: #bytes type: #uint64_t>
	r := self vmStackPeek: 0.
	(self likely: (self oopIsPtr: r)) ifTrue: [
		h := self vmMemLdw: r off: 0.
		ci := h bitAnd: SPUR_CLASS_INDEX_MASK.
		ci = SPUR_CLASS_ARRAY_IDX ifTrue: [
			n := self u64: (self vmMemLdbu: r off: 7).
			(self unlikely: n = (self u64Const: 255)) ifTrue: [
				n := self lshr: (self shl: (self vmMemLdq: r off: -8) by: 8) by: 8 ].
			self vmStackDrop: 1.
			self vmStackPush: (self oop: ((self shl: n by: 3) bitOr: SPUR_SMI_TAG)).
			^ self vmDispatchNext: 1 ].
		(ci = SPUR_CLASS_BYTESTRING_IDX and: [ ((self lshr: h by: SPUR_FORMAT_SHIFT) bitAnd: SPUR_FORMAT_MASK) >= SPUR_FMT_FIRST_BYTE ]) ifTrue: [
			n := self u64: (self vmMemLdbu: r off: 7).
			(self unlikely: n = (self u64Const: 255)) ifTrue: [
				n := self lshr: (self shl: (self vmMemLdq: r off: -8) by: 8) by: 8 ].
			bytes := self subU64: (n * (self u64Const: 8)) by: (self u64: ((self lshr: h by: SPUR_FORMAT_SHIFT) bitAnd: (self u32Const: 7))).
			self vmStackDrop: 1.
			self vmStackPush: (self oop: ((self shl: bytes by: 3) bitOr: SPUR_SMI_TAG)).
			^ self vmDispatchNext: 1 ].
		ci ~= SPUR_CLASS_BYTESTRING_IDX ifTrue: [
			^ self vmSendSelector: (self vmSpecialSelector: 18) nargs: 0 byteLen: 1 ] ].
	^ self vmColdGeneric
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendSpecial [
	<llvmirHandler: 'bc_send_special'>
	<returnTypeC: #Oop>
	| spIdx sel nargs |
	<var: #spIdx type: #uint32_t>
	<var: #sel type: #Oop>
	<var: #nargs type: #uint32_t>
	spIdx := self vmImmSlot.
	sel := self vmSpecialSelector: spIdx.
	nargs := self vmSpecialNargs: spIdx.
	^ self vmSendSelector: sel nargs: nargs byteLen: 1
]

{ #category : 'bytecodes - arithmetic' }
LLVMIRBytecodes >> bcSendSub [
	<llvmirHandler: 'bc_send_sub'>
	<returnTypeC: #Oop>
	| a r s d |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	<var: #s type: #Oop>
	<var: #d type: #double>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		(self unlikely: (self sub: r with: (self oop: (self subU64: (self uoop: a) by: (self u64Const: 1))) overflowInto: (self addressOf: s put: [ :val | s := val ]))) ifTrue: [
			^ self vmColdGeneric ].
		self vmStackDrop: 2.
		self vmStackPush: s.
		^ self vmDispatchNext: 1 ].
	((self oopIsSfloat: r) and: [ self oopIsSfloat: a ]) ifTrue: [
		d := (self spur64SfloatVal: r) - (self spur64SfloatVal: a).
		self vmStackDrop: 2.
		^ self spur64FinishFloat: d ].
	^ self vmColdArithMixed
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcSendSuperExt [
	<llvmirHandler: 'bc_send_super_ext'>
	<returnTypeC: #Oop>
	| b hd method nilVal lit litH cl sup supTag nargs rcvr |
	<var: #b type: #uint32_t>
	<var: #hd type: #uint64_t>
	<var: #method type: #Oop>
	<var: #nilVal type: #Oop>
	<var: #lit type: #Oop>
	<var: #litH type: #uint32_t>
	<var: #cl type: #Oop>
	<var: #sup type: #Oop>
	<var: #supTag type: #uint32_t>
	<var: #nargs type: #uint32_t>
	<var: #rcvr type: #Oop>
	b := self vmImmU8: 1.
	hd := self vmReadMethodHeader.
	method := self vmGetMethod.
	nilVal := self vmNil.
	"Last literal of CompiledMethod = method + 8 + (hd & 0x3FFF8)"
	lit := self oop: (self vmMemLdq: method off: 8 + (self i64: (hd bitAnd: (self u64Const: 16r3FFF8)))).
	(self unlikely: (self oopIsPtr: lit) not) ifTrue: [
		^ self vmColdGeneric ].
	litH := self vmMemLdw: lit off: 0.
	(self unlikely: (((litH bitAnd: SPUR_FWD_MASK) = (self u32Const: 0)
		or: [ ((self lshr: litH by: SPUR_FORMAT_SHIFT) bitAnd: SPUR_FORMAT_MASK) > (self u32Const: 5) ])
		or: [ (self vmMemLdbu: lit off: 7) < (self u32Const: 2) ])) ifTrue: [
		^ self vmColdGeneric ].
	cl := self oop: (self vmMemLdq: lit off: 16).
	(self unlikely: (((cl = nilVal
		or: [ (self oopIsPtr: cl) not ])
		or: [ ((self vmMemLdw: cl off: 0) bitAnd: SPUR_FWD_MASK) = (self u32Const: 0) ])
		or: [ (self vmMemLdbu: cl off: 7) < (self u32Const: 1) ])) ifTrue: [
		^ self vmColdGeneric ].
	sup := self oop: (self vmMemLdq: cl off: 8).
	(self unlikely: ((sup = nilVal
		or: [ (self oopIsPtr: sup) not ])
		or: [ ((self vmMemLdw: sup off: 0) bitAnd: SPUR_FWD_MASK) = (self u32Const: 0) ])) ifTrue: [
		^ self vmColdGeneric ].
	supTag := (self vmMemLdw: sup off: 4) bitAnd: SPUR_CLASS_INDEX_MASK.
	(self unlikely: supTag = (self u32Const: 0)) ifTrue: [
		^ self vmColdGeneric ].
	nargs := b bitAnd: (self u32Const: 7).
	self vmStackFlush.
	rcvr := self vmStackPeekDyn: nargs.
	(self unlikely: (self spur64IsForwarded: rcvr)) ifTrue: [
		^ self vmColdGeneric ].
	^ self vmSendSuper: (self vmReadLiteral: (self lshr: b by: 3)) superClassTag: supTag nargs: nargs byteLen: 2
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendValue0 [
	<llvmirHandler: 'bc_send_value_0'>
	<returnTypeC: #Oop>
	^ self vmSendClosureValue: 0 byteLen: 1
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> bcSendValue1 [
	<llvmirHandler: 'bc_send_value_1'>
	<returnTypeC: #Oop>
	^ self vmSendClosureValue: 1 byteLen: 1
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcStoreIvarU8 [
	<llvmirHandler: 'bc_store_ivar_u8'>
	<returnTypeC: #Oop>
	| idx r v h |
	<var: #idx type: #uint32_t>
	<var: #r type: #Oop>
	<var: #v type: #Oop>
	<var: #h type: #uint32_t>
	idx := self vmImmU8: 1.
	r := self vmGetReceiver.
	v := self vmStackPeek: 0.
	h := self vmMemLdw: r off: 0.
	(((self unlikely: (h bitAnd: SPUR_IMMUTABLE_BIT) ~= (self u32Const: 0))
		or: [ self unlikely: (h bitAnd: SPUR_CLASS_INDEX_MASK) = SPUR_CLASS_CONTEXT_IDX ])
		or: [ self unlikely: (self vmNeedsWriteBarrier: r headerLo: h val: v) ~= (self u32Const: 0) ]) ifTrue: [
		^ self vmColdGeneric ].
	self vmMemStq: r off: SPUR_BASE_HEADER_SIZE + ((self i64: idx) * 8) val: (self u64: v).
	^ self vmDispatchNext: 2
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcStoreRemoteTemp [
	<llvmirHandler: 'bc_store_remote_temp'>
	<returnTypeC: #Oop>
	| ri n tv v h |
	<var: #ri type: #uint32_t>
	<var: #n type: #uint32_t>
	<var: #tv type: #Oop>
	<var: #v type: #Oop>
	<var: #h type: #uint32_t>
	ri := self vmImmU8: 1.
	n := self vmImmU8: 2.
	tv := self vmGetTempDyn: n.
	v := self vmStackPeek: 0.
	h := self vmMemLdw: tv off: 0.
	(self unlikely: (self vmNeedsWriteBarrier: tv headerLo: h val: v) ~= (self u32Const: 0)) ifTrue: [
		^ self vmColdGeneric ].
	self vmMemStq: tv off: SPUR_BASE_HEADER_SIZE + ((self i64: ri) * 8) val: (self u64: v).
	^ self vmDispatchNext: 3
]

{ #category : 'bytecodes - extended' }
LLVMIRBytecodes >> bcStoreTempU8 [
	<llvmirHandler: 'bc_store_temp_u8'>
	<returnTypeC: #Oop>
	| idx v |
	<var: #idx type: #uint32_t>
	<var: #v type: #Oop>
	idx := self vmImmU8: 1.
	v := self vmStackPeek: 0.
	self vmSetTempDyn: idx val: v.
	^ self vmDispatchNext: 2
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> bitNotU64: x [
	<doNotGenerate>

	^ 16rFFFFFFFFFFFFFFFF bitXor: (self u64: x)
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> bitXorU32: a with: b [
	<doNotGenerate>

	^ (self u32: a) bitXor: (self u32: b)
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> boolToU32: aBoolean [
	<doNotGenerate>

	self assert: (aBoolean == true or: [ aBoolean == false ]).
	^ aBoolean ifTrue: [ 1 ] ifFalse: [ 0 ]
]

{ #category : 'spur64 helpers - simulation' }
LLVMIRBytecodes >> charFrom: v [
	<doNotGenerate>
	<llvmirIntrinsic: 'CHAR_FROM' returns: #Oop args: #(#uint64_t)>

	^ self oop: ((self shl: (self u64: v) by: 3) bitOr: SPUR_CHAR_TAG)
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> compare: lhs with: rhs op: aSymbol [
	"Template comparison op: lowered to concrete binary comparison in C;
	 executed via perform: in Smalltalk simulation (IEEE-754 safe for Floats)."
	<doNotGenerate>

	^ lhs perform: aSymbol with: rhs
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> fdiv: a by: b [
	<doNotGenerate>

	self assert: (a isFloat and: [ b isFloat ]).
	^ a / b
]

{ #category : 'templates' }
LLVMIRBytecodes >> fusedCompare: op invert: inv [
	<llvmirTemplate>
	<returnTypeC: #Oop>
	| a r x y |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	<var: #x type: #double>
	<var: #y type: #double>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		self vmStackDrop: 2.
		^ self vmBranchCondI1: (self bitXorU32: (self boolToU32: (self compare: r with: a op: op)) with: (self u32Const: inv)) ].
	((self oopIsSfloat: r) and: [ self oopIsSfloat: a ]) ifTrue: [
		x := self spur64SfloatVal: r.
		y := self spur64SfloatVal: a.
		self vmStackDrop: 2.
		^ self vmBranchCondI1: (self bitXorU32: (self boolToU32: (self compare: x with: y op: op)) with: (self u32Const: inv)) ].
	^ self vmColdArithMixed
]

{ #category : 'templates' }
LLVMIRBytecodes >> fusedIdentityCompare: op [
	<llvmirTemplate>
	<returnTypeC: #Oop>
	| a r |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self unlikely: ((self spur64IsForwarded: r) or: [ self spur64IsForwarded: a ])) ifTrue: [
		^ self vmColdGeneric ].
	self vmStackDrop: 2.
	^ self vmBranchCondI1: (self boolToU32: (self compare: r with: a op: op))
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> i32: x [
	<doNotGenerate>

	| low |
	low := x bitAnd: 16rFFFFFFFF.
	^ low >= 16r80000000
		ifTrue: [ low - 16r100000000 ]
		ifFalse: [ low ]
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> i64: x [
	<doNotGenerate>

	| low |
	low := x bitAnd: 16rFFFFFFFFFFFFFFFF.
	^ low >= 16r8000000000000000
		ifTrue: [ low - 16r10000000000000000 ]
		ifFalse: [ low ]
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> likely: aBoolean [
	<doNotGenerate>

	self assert: (aBoolean == true or: [ aBoolean == false ]).
	^ aBoolean
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> lshr: x by: shift [
	"Logical right shift of unsigned 64-bit integer x by shift (0..63)."
	<doNotGenerate>

	self assert: (x >= 0 and: [ shift >= 0 and: [ shift < 64 ] ]).
	^ (x bitAnd: 16rFFFFFFFFFFFFFFFF) bitShift: shift negated
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> oop: x [
	<doNotGenerate>

	^ self i64: x
]

{ #category : 'spur64 helpers - simulation' }
LLVMIRBytecodes >> oopIsChar: o [
	<doNotGenerate>
	<llvmirIntrinsic: 'OOP_IS_CHAR' returns: #int args: #(#Oop)>

	^ ((self uoop: o) bitAnd: SPUR_TAG_MASK) = SPUR_CHAR_TAG
]

{ #category : 'spur64 helpers - simulation' }
LLVMIRBytecodes >> oopIsPtr: o [
	<doNotGenerate>
	<llvmirIntrinsic: 'OOP_IS_PTR' returns: #int args: #(#Oop)>

	^ ((self uoop: o) bitAnd: SPUR_TAG_MASK) = 0
]

{ #category : 'spur64 helpers - simulation' }
LLVMIRBytecodes >> oopIsSfloat: o [
	<doNotGenerate>
	<llvmirIntrinsic: 'OOP_IS_SFLOAT' returns: #int args: #(#Oop)>

	^ ((self uoop: o) bitAnd: SPUR_TAG_MASK) = SPUR_SFLOAT_TAG
]

{ #category : 'spur64 helpers - simulation' }
LLVMIRBytecodes >> oopIsSmi: o [
	<doNotGenerate>
	<llvmirIntrinsic: 'OOP_IS_SMI' returns: #int args: #(#Oop)>

	^ ((self uoop: o) bitAnd: SPUR_SMI_TAG) ~= 0
]

{ #category : 'templates' }
LLVMIRBytecodes >> sendCompare: op [
	<llvmirTemplate>
	<returnTypeC: #Oop>
	| a r x y |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	<var: #x type: #double>
	<var: #y type: #double>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self likely: ((r bitAnd: a) bitAnd: 1) ~= 0) ifTrue: [
		self vmStackDrop: 2.
		^ self vmCmpBranchOrPush: (self boolToU32: (self compare: r with: a op: op)) byteLen: 1 ].
	((self oopIsSfloat: r) and: [ self oopIsSfloat: a ]) ifTrue: [
		x := self spur64SfloatVal: r.
		y := self spur64SfloatVal: a.
		self vmStackDrop: 2.
		^ self vmCmpBranchOrPush: (self boolToU32: (self compare: x with: y op: op)) byteLen: 1 ].
	^ self vmColdArithMixed
]

{ #category : 'templates' }
LLVMIRBytecodes >> sendIdentityCompare: op [
	<llvmirTemplate>
	<returnTypeC: #Oop>
	| a r |
	<var: #a type: #Oop>
	<var: #r type: #Oop>
	a := self vmStackPeek: 0.
	r := self vmStackPeek: 1.
	(self unlikely: ((self spur64IsForwarded: r) or: [ self spur64IsForwarded: a ])) ifTrue: [
		^ self vmColdGeneric ].
	self vmStackDrop: 2.
	^ self vmCmpBranchOrPush: (self boolToU32: (self compare: r with: a op: op)) byteLen: 1
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> shl: x by: shift [
	"Unsigned 64-bit left shift modulo 2^64."
	<doNotGenerate>

	self assert: (x >= 0 and: [ shift >= 0 and: [ shift < 64 ] ]).
	^ ((x bitAnd: 16rFFFFFFFFFFFFFFFF) bitShift: shift) bitAnd: 16rFFFFFFFFFFFFFFFF
]

{ #category : 'spur64 helpers - simulation' }
LLVMIRBytecodes >> smiFrom: v [
	<doNotGenerate>
	<llvmirIntrinsic: 'SMI_FROM' returns: #Oop args: #(#int64_t)>

	^ self oop: ((self shl: (self uoop: (self i64: v)) by: 3) bitOr: SPUR_SMI_TAG)
]

{ #category : 'spur64 helpers - simulation' }
LLVMIRBytecodes >> spur64FinishFloat: d [
	"Exact simulation of spur64_finish_float(double d) from vm_intrinsics.h."
	<doNotGenerate>
	<llvmirIntrinsic: 'spur64_finish_float' returns: #Oop args: #(#double)>

	| bits rot |
	bits := LLVMIRFloatBits bitsFromDouble: d.
	rot := ((bits bitShift: 1) bitOr: (bits bitShift: -63)) bitAnd: 16rFFFFFFFFFFFFFFFF.
	rot <= 1 ifTrue: [
		self vmStackPush: (self oop: ((self shl: rot by: 3) bitOr: SPUR_SFLOAT_TAG)).
		^ self vmDispatchNext: 1 ].
	rot := self subU64: rot by: (SPUR_SFLOAT_EXP_OFFSET bitShift: SPUR_SFLOAT_MANTISSA_BITS + 1).
	(self subU64: rot by: 2) < ((1 bitShift: 61) - 2) ifTrue: [
		self vmStackPush: (self oop: ((self shl: rot by: 3) bitOr: SPUR_SFLOAT_TAG)).
		^ self vmDispatchNext: 1 ].
	^ self vmColdFloatBox: d
]

{ #category : 'spur64 helpers - simulation' }
LLVMIRBytecodes >> spur64IsForwarded: oop [
	"Exact simulation of spur64_is_forwarded(Oop oop) from vm_intrinsics.h."
	<doNotGenerate>
	<llvmirIntrinsic: 'spur64_is_forwarded' returns: #int args: #(#Oop)>

	(self oopIsPtr: oop) ifTrue: [
		^ ((self vmMemLdw: oop off: 0) bitAnd: SPUR_FWD_MASK) = 0 ].
	^ false
]

{ #category : 'bytecodes - objects' }
LLVMIRBytecodes >> spur64IsPointCoord: o [
	<llvmirStaticInline: 'spur64_is_point_coord'>
	<returnTypeC: #int>
	<var: #o type: #Oop>
	(self likely: ((self uoop: o) bitAnd: (SPUR_SMI_TAG bitOr: SPUR_SFLOAT_TAG)) ~= (self u64Const: 0)) ifTrue: [
		^ true ].
	^ (self oopIsPtr: o) and: [ ((self vmMemLdw: o off: 0) bitAnd: SPUR_CLASS_INDEX_MASK) = SPUR_CLASS_FLOAT_IDX ]
]

{ #category : 'spur64 helpers - simulation' }
LLVMIRBytecodes >> spur64SfloatVal: oop [
	"Exact simulation of spur64_sfloat_val(Oop oop) from spur64_types.h."
	<doNotGenerate>
	<llvmirIntrinsic: 'spur64_sfloat_val' returns: #double args: #(#Oop)>

	| rot |
	rot := self lshr: (self u64: oop) by: 3.
	rot > 1 ifTrue: [
		rot := (rot + (SPUR_SFLOAT_EXP_OFFSET bitShift: SPUR_SFLOAT_MANTISSA_BITS + 1)) bitAnd: 16rFFFFFFFFFFFFFFFF ].
	rot := ((rot bitShift: 63) bitOr: (rot bitShift: -1)) bitAnd: 16rFFFFFFFFFFFFFFFF.
	^ LLVMIRFloatBits doubleFromBits: rot
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> sub: x with: y overflowInto: setterBlock [
	"Signed 64-bit two's-complement subtraction with overflow detection.
	 Translated to `__builtin_sub_overflow(x, y, &out)`."
	<doNotGenerate>

	| diff wrapped |
	self assert: (x >= -9223372036854775808 and: [ x <= 9223372036854775807 ]).
	self assert: (y >= -9223372036854775808 and: [ y <= 9223372036854775807 ]).
	diff := x - y.
	wrapped := self i64: diff.
	setterBlock value: wrapped.
	^ diff < -9223372036854775808 or: [ diff > 9223372036854775807 ]
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> subU64: a by: b [
	"Unsigned 64-bit wrapping subtraction (modulo 2^64)."
	<doNotGenerate>

	^ (a - b) bitAnd: 16rFFFFFFFFFFFFFFFF
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> u32: x [
	<doNotGenerate>

	^ x bitAnd: 16rFFFFFFFF
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> u32Const: anInteger [
	<doNotGenerate>

	^ anInteger bitAnd: 16rFFFFFFFF
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> u64: x [
	<doNotGenerate>

	^ x bitAnd: 16rFFFFFFFFFFFFFFFF
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> u64Const: anInteger [
	<doNotGenerate>

	^ anInteger bitAnd: 16rFFFFFFFFFFFFFFFF
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> udiv: a by: b [
	<doNotGenerate>

	self assert: (a >= 0 and: [ b > 0 ]).
	^ a // b
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> umod: a by: b [
	<doNotGenerate>

	self assert: (a >= 0 and: [ b > 0 ]).
	^ a \\ b
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> unlikely: aBoolean [
	<doNotGenerate>

	self assert: (aBoolean == true or: [ aBoolean == false ]).
	^ aBoolean
]

{ #category : 'typed operations - simulation' }
LLVMIRBytecodes >> uoop: x [
	<doNotGenerate>

	^ self u64: x
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmAllocEdenTry: bytes headroom: headroom [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_alloc_eden_try' returns: #Oop args: #(#uint64_t #uint64_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmAtCacheEntry: rcvr isPut: isPut [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_at_cache_entry' returns: #'uint64_t *' args: #(#Oop #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmBranchBackRel: delta byteLen: byteLen [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_branch_back_rel' returns: #Oop args: #(#int32_t #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmBranchCondI1: takeBranch [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_branch_cond_i1' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmBranchIfFalse: cond delta: delta byteLen: byteLen [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_branch_if_false' returns: #Oop args: #(#Oop #int32_t #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmBranchIfTrue: cond delta: delta byteLen: byteLen [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_branch_if_true' returns: #Oop args: #(#Oop #int32_t #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmBranchRel: delta byteLen: byteLen [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_branch_rel' returns: #Oop args: #(#int32_t #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmCmpBranchOrPush: condBool byteLen: byteLen [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_cmp_branch_or_push' returns: #Oop args: #(#uint32_t #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmColdArithMixed [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_cold_arith_mixed' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmColdContextIvar: idx [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_cold_context_ivar' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmColdFloatBox: val [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_cold_float_box' returns: #Oop args: #(#double)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmColdGeneric [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_cold_generic' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmColdMarryForClosure: numCopied [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_cold_marry_for_closure' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmColdMarryThisContext [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_cold_marry_this_context' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmDispatchNext: byteLen [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_dispatch_next' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmFalse [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_false' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmFrameContext [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_frame_context' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmFrameHasContext [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_frame_has_context' returns: #uint32_t args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmGetMethod [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_get_method' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmGetReceiver [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_get_receiver' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmGetTemp: idx [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_get_temp' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmGetTempDyn: idx [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_get_temp_dyn' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmGetTempFpOff: fpOff [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_get_temp_fp_off' returns: #Oop args: #(#int64_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmHasTos [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_has_tos' returns: #uint32_t args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmHiddenRoots [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_hidden_roots' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmImmI32 [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_imm_i32' returns: #int64_t args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmImmI321 [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_imm_i32_1' returns: #int64_t args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmImmI8: offset [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_imm_i8' returns: #int32_t args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmImmSlot [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_imm_slot' returns: #uint32_t args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmImmU8: offset [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_imm_u8' returns: #uint32_t args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmMemLdbu: base off: byteOff [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_mem_ldbu' returns: #uint32_t args: #(#Oop #int64_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmMemLdq: base off: byteOff [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_mem_ldq' returns: #uint64_t args: #(#Oop #int64_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmMemLdw: base off: byteOff [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_mem_ldw' returns: #uint32_t args: #(#Oop #int64_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmMemStb: base off: byteOff val: val [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_mem_stb' returns: #void args: #(#Oop #int64_t #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmMemStq: base off: byteOff val: val [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_mem_stq' returns: #void args: #(#Oop #int64_t #uint64_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmNeedsWriteBarrier: rcvr headerLo: headerLo val: val [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_needs_write_barrier' returns: #uint32_t args: #(#Oop #uint32_t #Oop)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmNil [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_nil' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmPeekNextOp [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_peek_next_op' returns: #uint32_t args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmPointHeader [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_point_header' returns: #uint64_t args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmReadLiteral: idx [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_read_literal' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmReadMethodHeader [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_read_method_header' returns: #uint64_t args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmReturnBlock: val [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_return_block' returns: #Oop args: #(#Oop)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmReturnMethod: val [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_return_method' returns: #Oop args: #(#Oop)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSendClosureValue: nargs byteLen: byteLen [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_send_closure_value' returns: #Oop args: #(#uint32_t #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSendPic: nargs [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_send_pic' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSendPicSpecial: nargs [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_send_pic_special' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSendSelector: selector nargs: nargs byteLen: byteLen [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_send_selector' returns: #Oop args: #(#Oop #uint32_t #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSendSuper: selector superClassTag: superClassTag nargs: nargs byteLen: byteLen [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_send_super' returns: #Oop args: #(#Oop #uint32_t #uint32_t #uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSetTemp: idx val: val [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_set_temp' returns: #void args: #(#uint32_t #Oop)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSetTempDyn: idx val: val [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_set_temp_dyn' returns: #void args: #(#uint32_t #Oop)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSetTempFpOff: fpOff val: val [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_set_temp_fp_off' returns: #void args: #(#int64_t #Oop)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSpecialNargs: idx [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_special_nargs' returns: #uint32_t args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmSpecialSelector: idx [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_special_selector' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmStackDrop: count [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_stack_drop' returns: #void args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmStackDropDyn: count [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_stack_drop_dyn' returns: #void args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmStackFlush [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_stack_flush' returns: #void args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmStackPeek: depth [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_stack_peek' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmStackPeekDyn: depth [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_stack_peek_dyn' returns: #Oop args: #(#uint32_t)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmStackPop [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_stack_pop' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmStackPush: value [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_stack_push' returns: #void args: #(#Oop)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmStackReplaceTop: value [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_stack_replace_top' returns: #void args: #(#Oop)>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmTrue [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_true' returns: #Oop args: #()>
	^ self subclassResponsibility
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodes >> vmTryFusePushOneAdd [
	<doNotGenerate>
	<llvmirIntrinsic: 'vm_try_fuse_push_one_add' returns: #uint32_t args: #()>
	^ self subclassResponsibility
]
