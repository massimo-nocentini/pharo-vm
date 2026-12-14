"
Comprehensive SUnit suite executing LLVMIRBytecodes directly in Pharo via
LLVMIRBytecodeSimulator.

Covers Spur64 SmallInteger arith/overflow/compare/shift, SmallFloat64 tagging
and mixed arith, pushes/returns/jumps/stores/remote-temps, AtCache & write
barriers & immutability, overflow headers, Point x/y/@, FullBlockClosure,
super-send guards, and all Pass 2 JIT helpers & fused superinstructions.
"
Class {
	#name : 'LLVMIRBytecodeSimulatorTest',
	#superclass : 'TestCase',
	#instVars : [
		'sim'
	],
	#pools : [
		'LLVMIRSpur64Constants'
	],
	#category : 'VMMakerTests-LLVMIR',
	#package : 'VMMakerTests',
	#tag : 'LLVMIR'
}

{ #category : 'running' }
LLVMIRBytecodeSimulatorTest >> setUp [

	super setUp.
	LLVMIRSpur64Constants initialize.
	sim := LLVMIRBytecodeSimulator new
]

{ #category : 'helpers' }
LLVMIRBytecodeSimulatorTest >> sfloat: aFloat [

	| bits rot |
	bits := LLVMIRFloatBits bitsFromDouble: aFloat.
	rot := ((bits bitShift: 1) bitOr: (bits bitShift: -63)) bitAnd: 16rFFFFFFFFFFFFFFFF.
	rot <= 1 ifTrue: [
		^ sim oop: ((rot bitShift: 3) bitOr: SPUR_SFLOAT_TAG) ].
	rot := sim subU64: rot by: (SPUR_SFLOAT_EXP_OFFSET bitShift: SPUR_SFLOAT_MANTISSA_BITS + 1).
	self assert: (sim subU64: rot by: 2) < ((1 bitShift: 61) - 2).
	^ sim oop: ((rot bitShift: 3) bitOr: SPUR_SFLOAT_TAG)
]

{ #category : 'helpers' }
LLVMIRBytecodeSimulatorTest >> smi: anInteger [

	^ sim smiFrom: anInteger
]

{ #category : 'tests - coverage' }
LLVMIRBytecodeSimulatorTest >> testAll126ManifestHandlersAndEdgeCaseGuards [
	"Comprehensive coverage test: executes every single remaining handler & edge-case
	 guard and asserts that all 126 manifest handlers run cleanly in Pharo simulation."

	| executed run rcvr assoc ctxObj fwd ba str arr sel supCls cls mth cb minSmi roots highCls |
	executed := IdentitySet new.
	run := [ :selector |
		executed add: selector.
		sim runHandler: selector ].

	"1. All 6 bcSend* comparisons + mixed SmallInt/Float coldArithMixed"
	#(
		#(#bcSendLt 3 5 1)
		#(#bcSendGt 5 3 1)
		#(#bcSendLe 5 5 1)
		#(#bcSendGe 5 5 1)
		#(#bcSendEq 5 5 1)
		#(#bcSendNe 5 6 1)
	) do: [ :spec |
		sim resetStack; push: (self smi: spec second); push: (self smi: spec third).
		self assert: (run value: spec first) equals: (LLVMIRContinuation kind: #cmpBranchOrPush arguments: { spec fourth. 1 }) ].

	sim resetStack; push: (self smi: 3); push: (self sfloat: 3.0).
	self assert: (run value: #bcSendAdd) kind equals: #coldArithMixed.
	sim resetStack; push: (self sfloat: 1.0); push: (self sfloat: -1.0).
	self assert: (run value: #bcSendAdd) kind equals: #dispatchNext.
	self assert: (sim spur64SfloatVal: sim stackTop) equals: 0.0.
	sim resetStack; push: (self sfloat: (2.0 raisedTo: -100)); push: (self sfloat: (2.0 raisedTo: -100)).
	self assert: (run value: #bcSendMul) kind equals: #coldFloatBox.

	"2. Mul int32 boundary (rv = 2^31, av = 1 must go cold even though product fits in 61-bit SmallInt)"
	sim resetStack; push: (self smi: (1 bitShift: 31)); push: (self smi: 1).
	self assert: (run value: #bcSendMul) kind equals: #coldGeneric.

	"3. Div/Mod/Intdiv with r = 0 (0/3=0 fast), r < 0 (cold), a = 0 (cold), and exact 2^32 - 1 vs 2^32 threshold"
	sim resetStack; push: (self smi: 0); push: (self smi: 3).
	self assert: (run value: #bcSendDiv) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 0).
	sim resetStack; push: (self smi: -6); push: (self smi: 3).
	self assert: (run value: #bcSendDiv) kind equals: #coldGeneric.
	sim resetStack; push: (self smi: 10); push: (self smi: 0).
	self assert: (run value: #bcSendDiv) kind equals: #coldGeneric.
	sim resetStack; push: (self smi: 10); push: (self smi: 0).
	self assert: (run value: #bcSendMod) kind equals: #coldGeneric.
	sim resetStack; push: (self smi: -10); push: (self smi: 3).
	self assert: (run value: #bcSendIntdiv) kind equals: #coldGeneric.
	sim resetStack; push: (self smi: (1 bitShift: 32) - 1); push: (self smi: 3).
	self assert: (run value: #bcSendIntdiv) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: (((1 bitShift: 32) - 1) // 3)).
	sim resetStack; push: (self smi: (1 bitShift: 32)); push: (self smi: 3).
	self assert: (run value: #bcSendIntdiv) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: ((1 bitShift: 32) // 3)).

	"4. PushOne #pass1Tos0 and minVal - 1 overflow"
	sim mode: #pass1Tos0; resetStack; push: (self smi: 10); bytecodeBytes: #[79 96].
	self assert: (run value: #bcPushOne) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(1)).
	minSmi := (1 bitShift: 60) negated.
	sim mode: #pass1Tos1; resetStack; push: (self smi: minSmi); bytecodeBytes: #[79 97].
	self assert: (run value: #bcPushOne) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(1)).

	"5. Extended u8 pushes & stores + Context ivar store guards + storeRemoteTemp"
	rcvr := sim builder buildArray: { self smi: 1. self smi: 2 } inSpace: #new.
	assoc := sim builder buildAssociationKey: sim nilObj value: (self smi: 44) inSpace: #old.
	ctxObj := sim builder buildObjectWithClassIndex: SPUR_CLASS_CONTEXT_IDX format: 3 slots: { self smi: 1. self smi: 2. self smi: 3. self smi: 4 } flags: 0 inSpace: #old.
	sim receiver: rcvr; literals: { assoc. self smi: 55 }.
	sim temps at: 1 put: rcvr.
	sim bytecodeBytes: #[227 0].
	self assert: (run value: #bcPushLitVarU8) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 44).
	sim bytecodeBytes: #[228 1].
	self assert: (run value: #bcPushLitU8) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 55).
	sim bytecodeBytes: #[229 0].
	self assert: (run value: #bcPushTempU8) kind equals: #dispatchNext.
	self assert: sim stackTop equals: rcvr.

	sim resetStack; push: (self smi: 12); bytecodeBytes: #[245 0].
	self assert: (run value: #bcPopStoreIvarU8) kind equals: #dispatchNext.
	self assert: (sim memory ldq: rcvr off: 8) equals: (self smi: 12).
	sim resetStack; push: (self smi: 13); bytecodeBytes: #[246 1].
	self assert: (run value: #bcStoreIvarU8) kind equals: #dispatchNext.
	self assert: (sim memory ldq: rcvr off: 16) equals: (self smi: 13).
	self assert: sim stackTop equals: (self smi: 13).
	sim receiver: ctxObj; resetStack; push: (self smi: 9); bytecodeBytes: #[245 0].
	self assert: (run value: #bcPopStoreIvarU8) kind equals: #coldGeneric.
	self assert: (run value: #bcStoreIvarU8) kind equals: #coldGeneric.

	sim receiver: rcvr; resetStack; push: (self smi: 70); bytecodeBytes: #[247 2].
	self assert: (run value: #bcPopStoreTempU8) kind equals: #dispatchNext.
	self assert: (sim temps at: 3) equals: (self smi: 70).
	sim resetStack; push: (self smi: 71); bytecodeBytes: #[248 2].
	self assert: (run value: #bcStoreTempU8) kind equals: #dispatchNext.
	self assert: (sim temps at: 3) equals: (self smi: 71).
	self assert: sim stackTop equals: (self smi: 71).

	sim resetStack; push: (self smi: 81); bytecodeBytes: #[252 1 0].
	self assert: (run value: #bcStoreRemoteTemp) kind equals: #dispatchNext.
	self assert: (sim memory ldq: rcvr off: 16) equals: (self smi: 81).
	self assert: sim stackTop equals: (self smi: 81).

	"6. at:put: edge guards + AtCache 252+4 overlap (513th word) + size bad-format + class >= 1024"
	ba := sim builder buildByteArray: #[1 2] inSpace: #new.
	sim installAtCacheFor: ba size: 2 fmt: 16 fixedFields: 0 isPut: 1.
	sim resetStack; push: ba; push: (self smi: 1); push: (self smi: -1).
	self assert: (run value: #bcSendAtPut) kind equals: #coldGeneric.
	sim resetStack; push: ba; push: (self smi: 3); push: (self smi: 1).
	self assert: (run value: #bcSendAtPut) kind equals: #coldGeneric.
	sim resetStack; push: (self smi: 5); push: (self smi: 1); push: (self smi: 2).
	self assert: (run value: #bcSendAtPut) kind equals: #coldGeneric.
	sim resetStack; push: ba; push: sim nilObj; push: (self smi: 2).
	self assert: (run value: #bcSendAtPut) kind equals: #sendSelector.

	str := sim builder buildByteString: 'ab' inSpace: #new.
	sim installAtCacheFor: str size: 2 fmt: 48 fixedFields: 0 isPut: 1.
	sim resetStack; push: str; push: (self smi: 1); push: (sim charFrom: 300).
	self assert: (run value: #bcSendAtPut) kind equals: #coldGeneric.

	"Force AtCache index 252 (rcvr with ((rcvr>>1)&252) == 252 -> rcvr = ...0x1F8) to exercise word 513"
	arr := 16r001201F8.
	sim memory stq: arr off: 0 val: ((2 bitShift: SPUR_NUM_SLOTS_SHIFT) bitOr: ((2 bitShift: SPUR_FORMAT_SHIFT) bitOr: SPUR_CLASS_ARRAY_IDX)).
	sim installAtCacheFor: arr size: 2 fmt: 2 fixedFields: 0 isPut: 1.
	sim resetStack; push: arr; push: (self smi: 1); push: (self smi: 99).
	self assert: (run value: #bcSendAtPut) kind equals: #dispatchNext.

	"size on ByteString with format < 16 -> coldGeneric"
	sim resetStack; push: (sim builder buildObjectWithClassIndex: SPUR_CLASS_BYTESTRING_IDX format: 1 slots: #() flags: 0 inSpace: #old).
	self assert: (run value: #bcSendSize) kind equals: #coldGeneric.

	"class on Character, SmallFloat, and classIndex = 1025 (2nd class table page)"
	highCls := sim builder buildArray: #() inSpace: #old.
	roots := sim builder buildHiddenRootsWithClassMap: (Dictionary new
		at: SPUR_CHAR_TAG put: highCls;
		at: SPUR_SFLOAT_TAG put: highCls;
		at: 1025 put: highCls;
		yourself).
	sim hiddenRootsObj: roots.
	sim resetStack; push: (sim charFrom: 65).
	self assert: (run value: #bcSendClass) kind equals: #dispatchNext.
	self assert: sim stackTop equals: highCls.
	sim resetStack; push: (self sfloat: 1.25).
	self assert: (run value: #bcSendClass) kind equals: #dispatchNext.
	self assert: sim stackTop equals: highCls.
	sim resetStack; push: (sim builder buildObjectWithClassIndex: 1025 format: 0 slots: #() flags: 0 inSpace: #old).
	self assert: (run value: #bcSendClass) kind equals: #dispatchNext.
	self assert: sim stackTop equals: highCls.

	"7. Remaining super-send guards + fullClosure nc=0/63 & forwarded literal"
	sel := sim builder buildByteString: 'm' inSpace: #old.
	fwd := sim builder buildForwarderWithClassIndex: SPUR_FWD_PUN inSpace: #old.
	sim literals: { sel }.
	sim bytecodeBytes: #[241 0].
	"non-ptr last literal"
	mth := sim builder buildCompiledCodeWithHeader: 8 literals: { self smi: 1 } inSpace: #old.
	sim method: mth header: 8; resetStack; push: rcvr.
	self assert: (run value: #bcSendSuperExt) kind equals: #coldGeneric.
	"forwarded last literal"
	mth := sim builder buildCompiledCodeWithHeader: 8 literals: { fwd } inSpace: #old.
	sim method: mth header: 8; resetStack; push: rcvr.
	self assert: (run value: #bcSendSuperExt) kind equals: #coldGeneric.
	"last literal format > 5"
	mth := sim builder buildCompiledCodeWithHeader: 8 literals: { ba } inSpace: #old.
	sim method: mth header: 8; resetStack; push: rcvr.
	self assert: (run value: #bcSendSuperExt) kind equals: #coldGeneric.
	"last literal slots < 2"
	mth := sim builder buildCompiledCodeWithHeader: 8 literals: { sim builder buildArray: { sim nilObj } inSpace: #old } inSpace: #old.
	sim method: mth header: 8; resetStack; push: rcvr.
	self assert: (run value: #bcSendSuperExt) kind equals: #coldGeneric.
	"nil class in assoc"
	assoc := sim builder buildAssociationKey: sim nilObj value: sim nilObj inSpace: #old.
	mth := sim builder buildCompiledCodeWithHeader: 8 literals: { assoc } inSpace: #old.
	sim method: mth header: 8; resetStack; push: rcvr.
	self assert: (run value: #bcSendSuperExt) kind equals: #coldGeneric.
	"forwarded class in assoc"
	assoc := sim builder buildAssociationKey: sim nilObj value: fwd inSpace: #old.
	mth := sim builder buildCompiledCodeWithHeader: 8 literals: { assoc } inSpace: #old.
	sim method: mth header: 8; resetStack; push: rcvr.
	self assert: (run value: #bcSendSuperExt) kind equals: #coldGeneric.
	"forwarded superclass"
	cls := sim builder buildClassWithSuperclass: fwd identityHash: 12 inSpace: #old.
	assoc := sim builder buildAssociationKey: sim nilObj value: cls inSpace: #old.
	mth := sim builder buildCompiledCodeWithHeader: 8 literals: { assoc } inSpace: #old.
	sim method: mth header: 8; resetStack; push: rcvr.
	self assert: (run value: #bcSendSuperExt) kind equals: #coldGeneric.
	"valid 0-arg super send"
	supCls := sim builder buildClassWithSuperclass: sim nilObj identityHash: 11 inSpace: #old.
	cls := sim builder buildClassWithSuperclass: supCls identityHash: 12 inSpace: #old.
	assoc := sim builder buildAssociationKey: sim nilObj value: cls inSpace: #old.
	mth := sim builder buildCompiledCodeWithHeader: 8 literals: { assoc } inSpace: #old.
	sim method: mth header: 8; resetStack; push: rcvr.
	self assert: (run value: #bcSendSuperExt) kind equals: #sendSuper.

	"fullClosure: forwarded literal, flag 128 + nc=0, flag 64 + nc=63"
	sim literals: { fwd }; bytecodeBytes: #[249 0 64]; resetStack.
	self assert: (run value: #bcPushFullClosure) kind equals: #coldGeneric.
	cb := sim builder buildCompiledCodeWithHeader: 0 literals: #() inSpace: #old.
	sim literals: { cb }; bytecodeBytes: #[249 0 192]; resetStack; push: rcvr.
	self assert: (run value: #bcPushFullClosure) kind equals: #dispatchNext.
	sim bytecodeBytes: #[249 0 127]; resetStack.
	63 timesRepeat: [ sim push: (self smi: 1) ].
	self assert: (run value: #bcPushFullClosure) kind equals: #dispatchNext.

	"8. All remaining Pass 2 JIT helpers & all 34 fused superinstructions"
	sim mode: #pass2.
	sim fpTemps at: -40 put: (self smi: 10); at: -48 put: (self smi: 20).
	sim immI32: -40; resetStack; push: (self smi: 99).
	self assert: (run value: #bcJitPopStoreTempFp) kind equals: #dispatchNext.
	self assert: (sim fpTemps at: -40) equals: (self smi: 99).
	sim resetStack; push: (self smi: 100).
	self assert: (run value: #bcJitStoreTempFp) kind equals: #dispatchNext.
	self assert: (sim fpTemps at: -40) equals: (self smi: 100).
	self assert: sim stackTop equals: (self smi: 100).

	self assert: (run value: #bcJitSendPic0) equals: (LLVMIRContinuation kind: #sendPic arguments: #(0)).
	self assert: (run value: #bcJitSendPic1) equals: (LLVMIRContinuation kind: #sendPic arguments: #(1)).
	self assert: (run value: #bcJitSendPic2) equals: (LLVMIRContinuation kind: #sendPic arguments: #(2)).
	sim bytecodeBytes: #[240 5].
	self assert: (run value: #bcJitSendPicN) equals: (LLVMIRContinuation kind: #sendPic arguments: #(5)).
	self assert: (run value: #bcJitSendPicSpecial0) equals: (LLVMIRContinuation kind: #sendPicSpecial arguments: #(0)).
	self assert: (run value: #bcJitSendPicSpecial1) equals: (LLVMIRContinuation kind: #sendPicSpecial arguments: #(1)).
	self assert: (run value: #bcJitSendPicSpecial2) equals: (LLVMIRContinuation kind: #sendPicSpecial arguments: #(2)).

	"All 12 bcFused*Jfalse/Jtrue"
	#(
		#(#bcFusedLtJfalse 3 5 0) #(#bcFusedGtJfalse 5 3 0)
		#(#bcFusedLeJfalse 5 5 0) #(#bcFusedGeJfalse 5 5 0)
		#(#bcFusedEqJfalse 5 5 0) #(#bcFusedNeJfalse 5 6 0)
		#(#bcFusedLtJtrue  3 5 1) #(#bcFusedGtJtrue  5 3 1)
		#(#bcFusedLeJtrue  5 5 1) #(#bcFusedGeJtrue  5 5 1)
		#(#bcFusedEqJtrue  5 5 1) #(#bcFusedNeJtrue  5 6 1)
	) do: [ :spec |
		sim resetStack; push: (self smi: spec second); push: (self smi: spec third).
		self assert: (run value: spec first) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: { spec fourth }) ].

	"All 4 fused identity + jump handlers"
	#(
		#(#bcFusedIdentJfalse 0) #(#bcFusedIdentJtrue 1)
		#(#bcFusedNotIdentJfalse 1) #(#bcFusedNotIdentJtrue 0)
	) do: [ :spec |
		sim resetStack; push: rcvr; push: rcvr.
		self assert: (run value: spec first) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: { spec second }) ].

	"Fused imm/temp compare-branch & nil/dup-nil (including forwarded receiver guard) & pushTempRetTop/SendPic0"
	sim immI32: (self smi: 5); resetStack; push: (self smi: 6).
	self assert: (run value: #bcFusedLeImmJfalse) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(1)).
	sim immI32: -48; resetStack; push: (self smi: 25).
	self assert: (run value: #bcFusedLeTempJfalse) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(1)).
	sim resetStack; push: (self smi: 20).
	self assert: (run value: #bcFusedLtTempJfalse) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(1)).

	sim resetStack; push: sim nilObj.
	self assert: (run value: #bcFusedIsNilJtrue) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(1)).
	sim resetStack; push: fwd.
	self assert: (run value: #bcFusedIsNilJtrue) kind equals: #coldGeneric.
	sim resetStack; push: rcvr.
	self assert: (run value: #bcFusedDupIsNilJfalse) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(1)).

	sim immI32: -48.
	self assert: (run value: #bcFusedPushTempRetTop) equals: (LLVMIRContinuation kind: #returnMethod arguments: { self smi: 20 }).
	sim resetStack.
	self assert: (run value: #bcFusedPushTempSendPic0) equals: (LLVMIRContinuation kind: #sendPic arguments: #(0)).
	self assert: sim stackTop equals: (self smi: 20).

	"Execute every remaining manifest handler not already run in this test so meta-coverage is 126/126"
	sim mode: #pass1Tos1; receiver: rcvr; immSlot: 0; bytecodeBytes: #[234 0 1 0].
	sim temps at: 2 put: rcvr.
	sim literals: { assoc. self smi: 1 }.
	#(
		#bcPushIvar #bcPushLitVar #bcPushLit #bcPushTemp #bcPushRcvr
		#bcPushTrue #bcPushFalse #bcPushNil #bcPushZero #bcPushThisContext #bcDup
		#bcReturnRcvr #bcReturnTrue #bcReturnFalse #bcReturnNil #bcReturnTop
		#bcReturnNilBlock #bcReturnTopBlock #bcExtNop
		#bcSendSub #bcSendBitshift #bcSendBitand #bcSendBitor
		#bcSendAt #bcSendIdentical #bcSendNotIdentical
		#bcSendValue0 #bcSendValue1 #bcSendMakePoint #bcSendPointX #bcSendPointY
		#bcSendSpecial #bcSendLit0 #bcSendLit1 #bcSendLit2
		#bcJumpShort #bcJumpTrueShort #bcJumpFalseShort
		#bcPopStoreIvar #bcPopStoreTemp #bcPop
		#bcExtbJump #bcPushIvarU8 #bcPushNewArray #bcPushIntU8 #bcPushCharU8
		#bcSendExt #bcJumpU8 #bcJumpTrueU8 #bcJumpFalseU8
		#bcPushRemoteTemp #bcPopStoreRemoteTemp
	) do: [ :sel2 |
		sim resetStack; push: (self smi: 5); push: (self smi: 3); push: (self smi: 2).
		run value: sel2 ].

	sim mode: #pass2; immI32: -40; immI321: -48.
	#(
		#bcJitFlushTos #bcJitColdFallback #bcJitJumpFwd #bcJitJumpBack
		#bcJitPushSmiImm #bcJitPushTempFp
		#bcFusedAddImm #bcFusedLtImmJfalse #bcFusedAddTemp #bcFusedSubTemp
		#bcFusedAdd1TempStore #bcFusedSub1TempStore #bcFusedAddTempsStore
		#bcFusedIsNilJfalse #bcFusedDupIsNilJtrue #bcFusedPushRcvrSendPic0
	) do: [ :sel2 |
		sim resetStack; push: (self smi: 5); push: (self smi: 3).
		run value: sel2 ].
	sim immI32: 8; resetStack.
	run value: #bcFusedPushIvarRetTop.

	self
		assert: executed
		equals: ((LLVMIRBytecodes handlerManifest select: [ :e | e isSymbol and: [ e ~~ #spur64IsPointCoord: ] ]) asIdentitySet)
]

{ #category : 'tests - objects' }
LLVMIRBytecodeSimulatorTest >> testAtAndAtPutArrayByteArrayStringAndGuards [

	| arr ba str oldArr newObj immutArr cont |
	"1. Pointer Array with fixedFields = 2"
	arr := sim builder buildObjectWithClassIndex: SPUR_CLASS_ARRAY_IDX format: 3 slots: { self smi: 10. self smi: 20. self smi: 30. self smi: 40 } flags: 0 inSpace: #new.
	sim installAtCacheFor: arr size: 2 fmt: 3 fixedFields: 2 isPut: 0.
	sim push: arr; push: (self smi: 2).
	cont := sim runHandler: #bcSendAt.
	self assert: cont equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(1)).
	self assert: sim stackTop equals: (self smi: 40).

	"Index 0 wraps uint64_t (0 - 1 = UINT64_MAX >= size) -> coldGeneric with untouched stack"
	sim stack removeAll.
	sim push: arr; push: (self smi: 0).
	cont := sim runHandler: #bcSendAt.
	self assert: cont kind equals: #coldGeneric.
	self assert: sim stack size equals: 2.

	"2. ByteArray at: & at:put:"
	ba := sim builder buildByteArray: #[10 20 255] inSpace: #new.
	sim installAtCacheFor: ba size: 3 fmt: 16 fixedFields: 0 isPut: 0.
	sim resetStack; push: ba; push: (self smi: 3).
	cont := sim runHandler: #bcSendAt.
	self assert: cont kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 255).

	sim installAtCacheFor: ba size: 3 fmt: 16 fixedFields: 0 isPut: 1.
	sim resetStack; push: ba; push: (self smi: 2); push: (self smi: 99).
	cont := sim runHandler: #bcSendAtPut.
	self assert: cont kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 99).
	self assert: (sim memory ldbu: ba off: 9) equals: 99.

	"Out-of-byte-range value (256) -> coldGeneric"
	sim resetStack; push: ba; push: (self smi: 2); push: (self smi: 256).
	self assert: (sim runHandler: #bcSendAtPut) kind equals: #coldGeneric.

	"3. ByteString at: & at:put: (Character)"
	str := sim builder buildByteString: 'ABC' inSpace: #new.
	sim installAtCacheFor: str size: 3 fmt: 48 fixedFields: 0 isPut: 0.
	sim resetStack; push: str; push: (self smi: 2).
	cont := sim runHandler: #bcSendAt.
	self assert: cont kind equals: #dispatchNext.
	self assert: sim stackTop equals: (sim charFrom: $B asciiValue).

	sim installAtCacheFor: str size: 3 fmt: 48 fixedFields: 0 isPut: 1.
	sim resetStack; push: str; push: (self smi: 1); push: (sim charFrom: $Z asciiValue).
	cont := sim runHandler: #bcSendAtPut.
	self assert: cont kind equals: #dispatchNext.
	self assert: (sim memory ldbu: str off: 8) equals: $Z asciiValue.

	"4. Immutable receiver -> coldGeneric"
	immutArr := sim builder buildObjectWithClassIndex: SPUR_CLASS_ARRAY_IDX format: 2 slots: { self smi: 1 } flags: SPUR_IMMUTABLE_BIT inSpace: #new.
	sim installAtCacheFor: immutArr size: 1 fmt: 2 fixedFields: 0 isPut: 1.
	sim resetStack; push: immutArr; push: (self smi: 1); push: (self smi: 2).
	self assert: (sim runHandler: #bcSendAtPut) kind equals: #coldGeneric.

	"5. OldSpace -> NewSpace write barrier triggers coldGeneric; remembered OldSpace succeeds"
	oldArr := sim builder buildArray: { sim nilObj } inSpace: #old.
	newObj := sim builder buildArray: { self smi: 7 } inSpace: #new.
	sim installAtCacheFor: oldArr size: 1 fmt: 2 fixedFields: 0 isPut: 1.
	sim resetStack; push: oldArr; push: (self smi: 1); push: newObj.
	self assert: (sim runHandler: #bcSendAtPut) kind equals: #coldGeneric.

	"Mark oldArr remembered -> fast path succeeds"
	sim memory stw: oldArr off: 0 val: ((sim memory ldw: oldArr off: 0) bitOr: SPUR_REMEMBERED_BIT).
	sim resetStack; push: oldArr; push: (self smi: 1); push: newObj.
	self assert: (sim runHandler: #bcSendAtPut) kind equals: #dispatchNext.
	self assert: (sim memory ldq: oldArr off: 8) equals: newObj.

	"6. Cache miss on pointer falls back to special selector send"
	sim resetStack; push: newObj; push: (self smi: 1).
	cont := sim runHandler: #bcSendAt.
	self assert: cont equals: (LLVMIRContinuation kind: #sendSelector arguments: { sim specialSelectorAt: 16. 1. 1 })
]

{ #category : 'tests - arithmetic' }
LLVMIRBytecodeSimulatorTest >> testBitOpsAndShifts [

	| cont |
	"bitAnd / bitOr"
	sim push: (self smi: 16rF0); push: (self smi: 16r3C).
	self assert: (sim runHandler: #bcSendBitand) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 16r30).

	sim resetStack; push: (self smi: 16rF0); push: (self smi: 16r0F).
	self assert: (sim runHandler: #bcSendBitor) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 16rFF).

	"bitShift right (negative n = -1, -61, and -62 cold)"
	sim resetStack; push: (self smi: -16); push: (self smi: -2).
	self assert: (sim runHandler: #bcSendBitshift) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: -4).

	sim resetStack; push: (self smi: -1); push: (self smi: -61).
	self assert: (sim runHandler: #bcSendBitshift) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: -1).

	sim resetStack; push: (self smi: 1); push: (self smi: -62).
	self assert: (sim runHandler: #bcSendBitshift) kind equals: #coldGeneric.

	"bitShift left (n = 59 ok, n = 60 overflows 61-bit SmallInt for v = 1 -> cold, n = 60 ok for v = -1 -> minVal, n = 61 cold)"
	sim resetStack; push: (self smi: 1); push: (self smi: 59).
	cont := sim runHandler: #bcSendBitshift.
	self assert: cont kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: (1 bitShift: 59)).

	sim resetStack; push: (self smi: 1); push: (self smi: 60).
	self assert: (sim runHandler: #bcSendBitshift) kind equals: #coldGeneric.

	sim resetStack; push: (self smi: -1); push: (self smi: 60).
	self assert: (sim runHandler: #bcSendBitshift) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: (1 bitShift: 60) negated).

	sim resetStack; push: (self smi: 0); push: (self smi: 61).
	self assert: (sim runHandler: #bcSendBitshift) kind equals: #coldGeneric
]

{ #category : 'tests - objects' }
LLVMIRBytecodeSimulatorTest >> testClassIdenticalAndSize [

	| smiCls arrCls roots arr bigArr str bigStr fwd cont |
	smiCls := sim builder buildArray: #() inSpace: #old.
	arrCls := sim builder buildArray: #() inSpace: #old.
	roots := sim builder buildHiddenRootsWithClassMap: (Dictionary new
		at: SPUR_SMI_TAG put: smiCls;
		at: SPUR_CLASS_ARRAY_IDX put: arrCls;
		yourself).
	sim hiddenRootsObj: roots.

	"class on immediate SmallInteger"
	sim push: (self smi: 42).
	self assert: (sim runHandler: #bcSendClass) kind equals: #dispatchNext.
	self assert: sim stackTop equals: smiCls.

	"class on pointer Array"
	arr := sim builder buildArray: { self smi: 1. self smi: 2. self smi: 3 } inSpace: #old.
	sim resetStack; push: arr.
	self assert: (sim runHandler: #bcSendClass) kind equals: #dispatchNext.
	self assert: sim stackTop equals: arrCls.

	"class on forwarder -> coldGeneric"
	fwd := sim builder buildForwarderWithClassIndex: SPUR_FWD_PUN inSpace: #old.
	sim resetStack; push: fwd.
	self assert: (sim runHandler: #bcSendClass) kind equals: #coldGeneric.

	"identical / notIdentical with forwarder guard (both classIndex 8 and 0)"
	sim resetStack; push: arr; push: arr.
	self assert: (sim runHandler: #bcSendIdentical) equals: (LLVMIRContinuation kind: #cmpBranchOrPush arguments: #(1 1)).
	sim resetStack; push: arr; push: arrCls.
	self assert: (sim runHandler: #bcSendNotIdentical) equals: (LLVMIRContinuation kind: #cmpBranchOrPush arguments: #(1 1)).
	sim resetStack; push: arr; push: fwd.
	self assert: (sim runHandler: #bcSendIdentical) kind equals: #coldGeneric.

	"size on Array (< 255 and >= 255 overflow header)"
	sim resetStack; push: arr.
	self assert: (sim runHandler: #bcSendSize) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 3).

	bigArr := sim builder buildOverflowHeaderObjectWithClassIndex: SPUR_CLASS_ARRAY_IDX format: 2 declaredSlots: 300 inSpace: #old.
	sim resetStack; push: bigArr.
	self assert: (sim runHandler: #bcSendSize) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 300).

	"size on ByteString with odd-format bits (len = 5 -> 1 slot * 8 - 3 = 5) and overflow header (300 slots, odd=2 -> 2398)"
	str := sim builder buildByteString: 'hello' inSpace: #old.
	sim resetStack; push: str.
	self assert: (sim runHandler: #bcSendSize) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 5).

	bigStr := sim builder buildOverflowHeaderObjectWithClassIndex: SPUR_CLASS_BYTESTRING_IDX format: SPUR_FMT_FIRST_BYTE + 2 declaredSlots: 300 inSpace: #old.
	sim resetStack; push: bigStr.
	self assert: (sim runHandler: #bcSendSize) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 2398).

	"size on non-Array/ByteString sends special selector #size (index 18)"
	sim resetStack; push: (sim builder buildObjectWithClassIndex: 70 format: 1 slots: { self smi: 1 } flags: 0 inSpace: #old).
	cont := sim runHandler: #bcSendSize.
	self assert: cont equals: (LLVMIRContinuation kind: #sendSelector arguments: { sim specialSelectorAt: 18. 0. 1 })
]

{ #category : 'tests - extended' }
LLVMIRBytecodeSimulatorTest >> testExtendedNewArrayAndFullClosure [

	| obj cb ctxObj rcvr cont savedFs |
	"1. bcPushNewArray: n = 0 (allocates 16 bytes, 0-slot header)"
	savedFs := sim freeStart.
	sim bytecodeBytes: #[234 0].
	cont := sim runHandler: #bcPushNewArray.
	self assert: cont equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(2)).
	obj := sim stackTop.
	self assert: obj equals: savedFs.
	self assert: sim freeStart equals: savedFs + 16.
	self assert: (sim memory ldbu: obj off: 7) equals: 0.

	"2. bcPushNewArray: n = 131 (pop 3 elements into array in exact order)"
	sim resetStack; push: (self smi: 10); push: (self smi: 20); push: (self smi: 30).
	sim bytecodeBytes: #[234 131].
	self assert: (sim runHandler: #bcPushNewArray) kind equals: #dispatchNext.
	obj := sim stackTop.
	self assert: sim stack size equals: 1.
	self assert: (sim memory ldq: obj off: 8) equals: (self smi: 10).
	self assert: (sim memory ldq: obj off: 16) equals: (self smi: 20).
	self assert: (sim memory ldq: obj off: 24) equals: (self smi: 30).

	"3. bcPushFullClosure: clean closure (flag 64 = ignore outerContext, nc = 2, numArgs = 1)"
	cb := sim builder buildCompiledCodeWithHeader: (1 bitShift: SPUR_METHOD_ARG_SHIFT) literals: #() inSpace: #old.
	rcvr := sim builder buildArray: #() inSpace: #old.
	sim receiver: rcvr.
	sim literals: { cb }.
	sim resetStack; push: (self smi: 11); push: (self smi: 22).
	sim bytecodeBytes: #[249 0 66]. "lit 0, b = 64 | 2"
	self assert: (sim runHandler: #bcPushFullClosure) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(3)).
	obj := sim stackTop.
	self assert: sim stack size equals: 1.
	self assert: (sim memory ldq: obj off: 8) equals: sim nilObj.
	self assert: (sim memory ldq: obj off: 16) equals: cb.
	self assert: (sim memory ldq: obj off: 24) equals: (self smi: 1).
	self assert: (sim memory ldq: obj off: 32) equals: rcvr.
	self assert: (sim memory ldq: obj off: 40) equals: (self smi: 11).
	self assert: (sim memory ldq: obj off: 48) equals: (self smi: 22).

	"4. bcPushFullClosure: unmarried frame triggers coldMarryForClosure:"
	sim frameHasContext: false.
	sim resetStack; push: (self smi: 99).
	sim bytecodeBytes: #[249 0 1].
	self assert: (sim runHandler: #bcPushFullClosure) equals: (LLVMIRContinuation kind: #coldMarryForClosure arguments: #(1)).

	"5. bcPushFullClosure: married frame + flag 128 (receiver on stack below copied values)"
	ctxObj := sim builder buildObjectWithClassIndex: SPUR_CLASS_CONTEXT_IDX format: 3 slots: #() flags: 0 inSpace: #old.
	sim frameHasContext: true; frameContext: ctxObj.
	sim resetStack; push: (self smi: 5); push: (self smi: 6).
	sim bytecodeBytes: #[249 0 129]. "128 | 1 -> rcvr=5, copied[0]=6"
	self assert: (sim runHandler: #bcPushFullClosure) kind equals: #dispatchNext.
	obj := sim stackTop.
	self assert: (sim memory ldq: obj off: 8) equals: ctxObj.
	self assert: (sim memory ldq: obj off: 32) equals: (self smi: 5).
	self assert: (sim memory ldq: obj off: 40) equals: (self smi: 6).

	"6. Headroom check (64*8 bytes) triggers coldGeneric when Eden is tight"
	sim scavengeThreshold: sim freeStart + 100.
	sim stack removeAll.
	sim bytecodeBytes: #[249 0 64].
	self assert: (sim runHandler: #bcPushFullClosure) kind equals: #coldGeneric
]

{ #category : 'tests - extended' }
LLVMIRBytecodeSimulatorTest >> testExtendedSuperSendAndGuards [

	| sel supCls cls assoc mth rcvr fwd cont |
	sel := sim builder buildByteString: 'foo:' inSpace: #old.
	supCls := sim builder buildClassWithSuperclass: sim nilObj identityHash: 42 inSpace: #old.
	cls := sim builder buildClassWithSuperclass: supCls identityHash: 43 inSpace: #old.
	assoc := sim builder buildAssociationKey: sim nilObj value: cls inSpace: #old.
	"Method with 2 literals -> last literal at method + 8 + (2 * 8) = +24 -> hd = 2 << 3 = 16"
	mth := sim builder buildCompiledCodeWithHeader: 16 literals: { sel. assoc } inSpace: #old.
	rcvr := sim builder buildArray: #() inSpace: #old.

	sim method: mth header: 16.
	sim literals: { sel. assoc }.
	sim resetStack; push: rcvr; push: (self smi: 7).
	sim bytecodeBytes: #[241 1]. "lit 0, nargs 1"
	cont := sim runHandler: #bcSendSuperExt.
	self assert: cont equals: (LLVMIRContinuation kind: #sendSuper arguments: { sel. 42. 1. 2 }).

	"Guard: forwarded receiver -> coldGeneric"
	fwd := sim builder buildForwarderWithClassIndex: SPUR_FWD_PUN inSpace: #old.
	sim resetStack; push: fwd; push: (self smi: 7).
	self assert: (sim runHandler: #bcSendSuperExt) kind equals: #coldGeneric.

	"Guard: supTag = 0 (unhashed superclass) -> coldGeneric"
	supCls := sim builder buildClassWithSuperclass: sim nilObj identityHash: 0 inSpace: #old.
	cls := sim builder buildClassWithSuperclass: supCls identityHash: 43 inSpace: #old.
	assoc := sim builder buildAssociationKey: sim nilObj value: cls inSpace: #old.
	mth := sim builder buildCompiledCodeWithHeader: 16 literals: { sel. assoc } inSpace: #old.
	sim method: mth header: 16.
	sim resetStack; push: rcvr; push: (self smi: 7).
	self assert: (sim runHandler: #bcSendSuperExt) kind equals: #coldGeneric.

	"Guard: nil superclass -> coldGeneric"
	cls := sim builder buildClassWithSuperclass: sim nilObj identityHash: 43 inSpace: #old.
	assoc := sim builder buildAssociationKey: sim nilObj value: cls inSpace: #old.
	mth := sim builder buildCompiledCodeWithHeader: 16 literals: { sel. assoc } inSpace: #old.
	sim method: mth header: 16.
	sim resetStack; push: rcvr; push: (self smi: 7).
	self assert: (sim runHandler: #bcSendSuperExt) kind equals: #coldGeneric
]

{ #category : 'tests - fused' }
LLVMIRBytecodeSimulatorTest >> testPass2HelpersAndFusedSuperinstructions [

	| ctxObj normalObj |
	sim mode: #pass2.

	"JIT helpers"
	self assert: (sim runHandler: #bcJitFlushTos) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(0)).
	self assert: (sim runHandler: #bcJitColdFallback) kind equals: #coldGeneric.
	self assert: (sim runHandler: #bcJitJumpFwd) equals: (LLVMIRContinuation kind: #branchRel arguments: #(0 0)).
	self assert: (sim runHandler: #bcJitJumpBack) equals: (LLVMIRContinuation kind: #branchBackRel arguments: #(0 0)).

	sim immI32: (self smi: 123).
	self assert: (sim runHandler: #bcJitPushSmiImm) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 123).

	sim fpTemps at: -40 put: (self smi: 10); at: -48 put: (self smi: 25).
	sim immI32: -40.
	self assert: (sim runHandler: #bcJitPushTempFp) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 10).

	"Fused add/sub/compare temp & imm"
	sim immI32: 8. "+1 tagged delta"
	self assert: (sim runHandler: #bcFusedAddImm) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 11).

	sim immI32: (self smi: 11).
	self assert: (sim runHandler: #bcFusedLtImmJfalse) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(1)).

	sim resetStack; push: (self smi: 10).
	sim immI32: -48.
	self assert: (sim runHandler: #bcFusedAddTemp) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 35).

	self assert: (sim runHandler: #bcFusedSubTemp) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 10).

	"State-0 temp update fusions"
	sim immI32: -40; immI321: -40.
	self assert: (sim runHandler: #bcFusedAdd1TempStore) kind equals: #dispatchNext.
	self assert: (sim fpTemps at: -40) equals: (self smi: 11).
	self assert: (sim runHandler: #bcFusedSub1TempStore) kind equals: #dispatchNext.
	self assert: (sim fpTemps at: -40) equals: (self smi: 10).
	sim immI32: -40; immI321: -48.
	self assert: (sim runHandler: #bcFusedAddTempsStore) kind equals: #dispatchNext.
	self assert: (sim fpTemps at: -40) equals: (self smi: 35).

	"All 12 fused compare-branch superinstructions (SmallInt + SmallFloat64)"
	sim resetStack; push: (self smi: 3); push: (self smi: 5).
	self assert: (sim runHandler: #bcFusedLtJfalse) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(0)).
	sim resetStack; push: (self smi: 5); push: (self smi: 3).
	self assert: (sim runHandler: #bcFusedLtJfalse) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(1)).
	sim resetStack; push: (self sfloat: 2.5); push: (self sfloat: 2.5).
	self assert: (sim runHandler: #bcFusedEqJtrue) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(1)).

	"Fused nil & dup-nil checks"
	sim resetStack; push: sim nilObj.
	self assert: (sim runHandler: #bcFusedIsNilJfalse) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(0)).
	self assert: sim stack isEmpty.

	sim resetStack; push: sim nilObj.
	self assert: (sim runHandler: #bcFusedDupIsNilJtrue) equals: (LLVMIRContinuation kind: #branchCondI1 arguments: #(1)).
	self assert: sim stack size equals: 1.

	"Fused pushIvar + returnTop Context guard (byteOff <= 24 -> cold; byteOff = 32 -> fast)"
	ctxObj := sim builder buildObjectWithClassIndex: SPUR_CLASS_CONTEXT_IDX format: 3 slots: { self smi: 1. self smi: 2. self smi: 3. self smi: 4 } flags: 0 inSpace: #old.
	sim receiver: ctxObj; immI32: 16.
	self assert: (sim runHandler: #bcFusedPushIvarRetTop) kind equals: #coldGeneric.
	sim immI32: 32.
	self assert: (sim runHandler: #bcFusedPushIvarRetTop) equals: (LLVMIRContinuation kind: #returnMethod arguments: { self smi: 4 }).

	normalObj := sim builder buildArray: { self smi: 77 } inSpace: #old.
	sim receiver: normalObj; immI32: 8.
	self assert: (sim runHandler: #bcFusedPushIvarRetTop) equals: (LLVMIRContinuation kind: #returnMethod arguments: { self smi: 77 }).

	"Fused pushRcvr/pushTemp + sendPic0"
	sim stack removeAll.
	self assert: (sim runHandler: #bcFusedPushRcvrSendPic0) equals: (LLVMIRContinuation kind: #sendPic arguments: #(0)).
	self assert: sim stackTop equals: normalObj
]

{ #category : 'tests - objects' }
LLVMIRBytecodeSimulatorTest >> testPointMakeXY [

	| bf pt cont |
	"Point @ with SmallInt and BoxedFloat64 coordinates"
	bf := sim builder buildBoxedFloat: 3.5 inSpace: #old.
	sim push: (self smi: 10); push: bf.
	cont := sim runHandler: #bcSendMakePoint.
	self assert: cont equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(1)).
	pt := sim stackTop.
	self assert: sim stack size equals: 1.
	self assert: (sim memory ldq: pt off: 0) equals: sim pointHeader.
	self assert: (sim memory ldq: pt off: 8) equals: (self smi: 10).
	self assert: (sim memory ldq: pt off: 16) equals: bf.

	"Point x / y fast paths"
	self assert: (sim runHandler: #bcSendPointX) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 10).

	sim resetStack; push: pt.
	self assert: (sim runHandler: #bcSendPointY) kind equals: #dispatchNext.
	self assert: sim stackTop equals: bf.

	"Non-point receiver falls back to special selector #x (30)"
	sim resetStack; push: (self smi: 5).
	cont := sim runHandler: #bcSendPointX.
	self assert: cont equals: (LLVMIRContinuation kind: #sendSelector arguments: { sim specialSelectorAt: 30. 0. 1 }).

	"Non-coordinate falls back to special selector #@ (11)"
	sim resetStack; push: sim nilObj; push: (self smi: 1).
	cont := sim runHandler: #bcSendMakePoint.
	self assert: cont equals: (LLVMIRContinuation kind: #sendSelector arguments: { sim specialSelectorAt: 11. 1. 1 })
]

{ #category : 'tests - pushes' }
LLVMIRBytecodeSimulatorTest >> testPushNilAndPushOnePeepholesAcrossModes [

	| maxSmi |
	"bcPushNil: dead pushNil; pop (216) skips 2 bytes in Pass 1"
	sim mode: #pass1Tos1.
	sim bytecodeBytes: #[77 216].
	self assert: (sim runHandler: #bcPushNil) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(2)).

	"bcPushNil: fused pushNil; == (118) with TOS cached"
	sim push: sim nilObj.
	sim bytecodeBytes: #[77 118].
	self assert: (sim runHandler: #bcPushNil) equals: (LLVMIRContinuation kind: #cmpBranchOrPush arguments: #(1 2)).
	self assert: sim stack isEmpty.

	"bcPushNil: Pass 2 folds vm_peek_next_op to 0 -> normal pushNil"
	sim mode: #pass2.
	sim bytecodeBytes: #[77 216].
	self assert: (sim runHandler: #bcPushNil) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(1)).
	self assert: sim stackTop equals: sim nilObj.

	"bcPushOne: fused + (96) and - (97) in #pass1Tos1"
	sim mode: #pass1Tos1.
	sim resetStack; push: (self smi: 41).
	sim bytecodeBytes: #[79 96].
	self assert: (sim runHandler: #bcPushOne) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(2)).
	self assert: sim stackTop equals: (self smi: 42).

	sim bytecodeBytes: #[79 97].
	self assert: (sim runHandler: #bcPushOne) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(2)).
	self assert: sim stackTop equals: (self smi: 41).

	"bcPushOne: overflow falls through to plain push 1 (byteLen 1)"
	maxSmi := (1 bitShift: 60) - 1.
	sim resetStack; push: (self smi: maxSmi).
	sim bytecodeBytes: #[79 96].
	self assert: (sim runHandler: #bcPushOne) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(1)).
	self assert: sim stack size equals: 2.
	self assert: sim stackTop equals: (self smi: 1)
]

{ #category : 'tests - coverage' }
LLVMIRBytecodeSimulatorTest >> testPushesReturnsJumpsStoresAndSends [

	| rcvr assoc fwd ctxObj permObj |
	rcvr := sim builder buildArray: { self smi: 11. self smi: 22 } inSpace: #new.
	assoc := sim builder buildAssociationKey: sim nilObj value: (self smi: 77) inSpace: #old.
	fwd := sim builder buildForwarderWithClassIndex: 0 inSpace: #old.
	sim receiver: rcvr.
	sim literals: { assoc. fwd. self smi: 99 }.
	sim temps at: 1 put: (self smi: 55); at: 2 put: (self smi: 66).

	"Pushes"
	sim immSlot: 1.
	self assert: (sim runHandler: #bcPushIvar) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 22).

	sim immSlot: 0.
	self assert: (sim runHandler: #bcPushLitVar) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 77).
	sim immSlot: 1.
	self assert: (sim runHandler: #bcPushLitVar) kind equals: #coldGeneric.

	sim immSlot: 2.
	self assert: (sim runHandler: #bcPushLit) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 99).

	sim immSlot: 0.
	self assert: (sim runHandler: #bcPushTemp) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 55).

	self assert: (sim runHandler: #bcPushRcvr) kind equals: #dispatchNext.
	self assert: sim stackTop equals: rcvr.
	self assert: (sim runHandler: #bcPushTrue) kind equals: #dispatchNext.
	self assert: sim stackTop equals: sim trueObj.
	self assert: (sim runHandler: #bcPushFalse) kind equals: #dispatchNext.
	self assert: sim stackTop equals: sim falseObj.
	self assert: (sim runHandler: #bcPushZero) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 0).

	"thisContext married vs unmarried"
	sim frameHasContext: false.
	self assert: (sim runHandler: #bcPushThisContext) kind equals: #coldMarryThisContext.
	ctxObj := sim builder buildObjectWithClassIndex: SPUR_CLASS_CONTEXT_IDX format: 3 slots: #() flags: 0 inSpace: #old.
	sim frameHasContext: true; frameContext: ctxObj.
	self assert: (sim runHandler: #bcPushThisContext) kind equals: #dispatchNext.
	self assert: sim stackTop equals: ctxObj.

	"dup & pop & extNop"
	sim resetStack; push: (self smi: 12).
	self assert: (sim runHandler: #bcDup) kind equals: #dispatchNext.
	self assert: sim stack size equals: 2.
	self assert: (sim runHandler: #bcPop) kind equals: #dispatchNext.
	self assert: sim stack size equals: 1.
	self assert: (sim runHandler: #bcExtNop) kind equals: #dispatchNext.

	"Returns"
	self assert: (sim runHandler: #bcReturnRcvr) equals: (LLVMIRContinuation kind: #returnMethod arguments: { rcvr }).
	self assert: (sim runHandler: #bcReturnTrue) equals: (LLVMIRContinuation kind: #returnMethod arguments: { sim trueObj }).
	self assert: (sim runHandler: #bcReturnFalse) equals: (LLVMIRContinuation kind: #returnMethod arguments: { sim falseObj }).
	self assert: (sim runHandler: #bcReturnNil) equals: (LLVMIRContinuation kind: #returnMethod arguments: { sim nilObj }).
	self assert: (sim runHandler: #bcReturnTop) equals: (LLVMIRContinuation kind: #returnMethod arguments: { self smi: 12 }).
	self assert: (sim runHandler: #bcReturnNilBlock) equals: (LLVMIRContinuation kind: #returnBlock arguments: { sim nilObj }).
	self assert: (sim runHandler: #bcReturnTopBlock) equals: (LLVMIRContinuation kind: #returnBlock arguments: { self smi: 12 }).

	"Jumps"
	sim immSlot: 4.
	self assert: (sim runHandler: #bcJumpShort) equals: (LLVMIRContinuation kind: #branchRel arguments: #(5 1)).
	self assert: (sim runHandler: #bcJumpTrueShort) equals: (LLVMIRContinuation kind: #branchIfTrue arguments: { self smi: 12. 5. 1 }).
	self assert: (sim runHandler: #bcJumpFalseShort) equals: (LLVMIRContinuation kind: #branchIfFalse arguments: { self smi: 12. 5. 1 }).
	sim bytecodeBytes: #[242 20].
	self assert: (sim runHandler: #bcJumpU8) equals: (LLVMIRContinuation kind: #branchRel arguments: #(20 2)).
	self assert: (sim runHandler: #bcJumpTrueU8) equals: (LLVMIRContinuation kind: #branchIfTrue arguments: { self smi: 12. 20. 2 }).
	self assert: (sim runHandler: #bcJumpFalseU8) equals: (LLVMIRContinuation kind: #branchIfFalse arguments: { self smi: 12. 20. 2 }).

	"Stores & PermSpace write barrier"
	sim immSlot: 0; resetStack; push: (self smi: 33).
	self assert: (sim runHandler: #bcPopStoreIvar) kind equals: #dispatchNext.
	self assert: (sim memory ldq: rcvr off: 8) equals: (self smi: 33).

	permObj := sim builder buildArray: { sim nilObj } inSpace: #perm.
	sim receiver: permObj; immSlot: 0; resetStack; push: rcvr.
	self assert: (sim runHandler: #bcPopStoreIvar) kind equals: #coldGeneric.

	sim receiver: rcvr; immSlot: 1; resetStack; push: (self smi: 88).
	self assert: (sim runHandler: #bcPopStoreTemp) kind equals: #dispatchNext.
	self assert: (sim temps at: 2) equals: (self smi: 88).

	"Sends & u8 pushes"
	self assert: (sim runHandler: #bcSendValue0) equals: (LLVMIRContinuation kind: #sendClosureValue arguments: #(0 1)).
	self assert: (sim runHandler: #bcSendValue1) equals: (LLVMIRContinuation kind: #sendClosureValue arguments: #(1 1)).
	sim immSlot: 2.
	self assert: (sim runHandler: #bcSendLit0) equals: (LLVMIRContinuation kind: #sendSelector arguments: { self smi: 99. 0. 1 }).
	self assert: (sim runHandler: #bcSendLit1) equals: (LLVMIRContinuation kind: #sendSelector arguments: { self smi: 99. 1. 1 }).
	self assert: (sim runHandler: #bcSendLit2) equals: (LLVMIRContinuation kind: #sendSelector arguments: { self smi: 99. 2. 1 }).
	sim immSlot: 16.
	self assert: (sim runHandler: #bcSendSpecial) equals: (LLVMIRContinuation kind: #sendSelector arguments: { sim specialSelectorAt: 16. 1. 1 }).
	sim bytecodeBytes: #[240 19]. "lit 2, nargs 3"
	self assert: (sim runHandler: #bcSendExt) equals: (LLVMIRContinuation kind: #sendSelector arguments: { self smi: 99. 3. 2 }).
	sim bytecodeBytes: #[236 65].
	self assert: (sim runHandler: #bcPushIntU8) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 65).
	self assert: (sim runHandler: #bcPushCharU8) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (sim charFrom: 65)
]

{ #category : 'tests - extended' }
LLVMIRBytecodeSimulatorTest >> testRemoteTempsAndExtbJumpAndContextIvar [

	| tv ctxObj |
	"Remote temps"
	tv := sim builder buildArray: { self smi: 10. self smi: 20 } inSpace: #new.
	sim temps at: 3 put: tv.
	sim bytecodeBytes: #[251 1 2]. "ri=1, tempIdx=2"
	self assert: (sim runHandler: #bcPushRemoteTemp) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(3)).
	self assert: sim stackTop equals: (self smi: 20).

	sim resetStack; push: (self smi: 99).
	sim bytecodeBytes: #[253 0 2].
	self assert: (sim runHandler: #bcPopStoreRemoteTemp) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(3)).
	self assert: sim stack isEmpty.
	self assert: (sim memory ldq: tv off: 8) equals: (self smi: 99).

	"extB + extUnconditionalJump forward & backward"
	sim bytecodeBytes: #[225 255 237 240]. "i8(-1)*256 + 240 = -16 -> backward!"
	self assert: (sim runHandler: #bcExtbJump) equals: (LLVMIRContinuation kind: #branchBackRel arguments: #(-16 4)).

	sim bytecodeBytes: #[225 1 237 10]. "1*256 + 10 = 266 -> forward!"
	self assert: (sim runHandler: #bcExtbJump) equals: (LLVMIRContinuation kind: #branchRel arguments: #(266 4)).

	sim bytecodeBytes: #[225 0 200 0]. "non-237 -> cold"
	self assert: (sim runHandler: #bcExtbJump) kind equals: #coldGeneric.

	"Context ivar guard on bcPushIvarU8 (idx <= 2 -> coldContextIvar; idx = 3 -> fast)"
	ctxObj := sim builder buildObjectWithClassIndex: SPUR_CLASS_CONTEXT_IDX format: 3 slots: { self smi: 1. self smi: 2. self smi: 3. self smi: 44 } flags: 0 inSpace: #old.
	sim receiver: ctxObj.
	sim bytecodeBytes: #[226 2].
	self assert: (sim runHandler: #bcPushIvarU8) equals: (LLVMIRContinuation kind: #coldContextIvar arguments: #(2)).

	sim bytecodeBytes: #[226 3].
	self assert: (sim runHandler: #bcPushIvarU8) equals: (LLVMIRContinuation kind: #dispatchNext arguments: #(2)).
	self assert: sim stackTop equals: (self smi: 44)
]

{ #category : 'tests - arithmetic' }
LLVMIRBytecodeSimulatorTest >> testSmallFloat64ArithmeticAndComparisons [

	| cont |
	"Addition & subtraction"
	sim push: (self sfloat: 1.5); push: (self sfloat: 2.25).
	self assert: (sim runHandler: #bcSendAdd) kind equals: #dispatchNext.
	self assert: (sim spur64SfloatVal: sim stackTop) equals: 3.75.

	sim resetStack; push: (self sfloat: 5.5); push: (self sfloat: 2.25).
	self assert: (sim runHandler: #bcSendSub) kind equals: #dispatchNext.
	self assert: (sim spur64SfloatVal: sim stackTop) equals: 3.25.

	"Multiplication overflowing SmallFloat64 range -> coldFloatBox"
	sim resetStack; push: (self sfloat: (2.0 raisedTo: 120)); push: (self sfloat: (2.0 raisedTo: 20)).
	cont := sim runHandler: #bcSendMul.
	self assert: cont kind equals: #coldFloatBox.
	self assert: cont arguments first equals: (2.0 raisedTo: 140).

	"Division normal vs division by 0.0 / -0.0 (both fall back to coldArithMixed)"
	sim resetStack; push: (self sfloat: 7.5); push: (self sfloat: 2.5).
	self assert: (sim runHandler: #bcSendDiv) kind equals: #dispatchNext.
	self assert: (sim spur64SfloatVal: sim stackTop) equals: 3.0.

	sim resetStack; push: (self sfloat: 1.0); push: (self sfloat: 0.0).
	self assert: (sim runHandler: #bcSendDiv) kind equals: #coldArithMixed.

	sim resetStack; push: (self sfloat: 1.0); push: (self sfloat: -0.0).
	self assert: (sim runHandler: #bcSendDiv) kind equals: #coldArithMixed.

	"SmallFloat64 comparisons (-0.0 == 0.0 is true!)"
	sim resetStack; push: (self sfloat: -0.0); push: (self sfloat: 0.0).
	self assert: (sim runHandler: #bcSendEq) equals: (LLVMIRContinuation kind: #cmpBranchOrPush arguments: #(1 1))
]

{ #category : 'tests - arithmetic' }
LLVMIRBytecodeSimulatorTest >> testSmallIntegerArithOverflowAndDivMod [

	| maxSmi minSmi big1 big2 |
	maxSmi := (1 bitShift: 60) - 1.
	minSmi := (1 bitShift: 60) negated.

	"Add & overflow"
	sim push: (self smi: 20); push: (self smi: 22).
	self assert: (sim runHandler: #bcSendAdd) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 42).

	sim resetStack; push: (self smi: maxSmi); push: (self smi: 1).
	self assert: (sim runHandler: #bcSendAdd) kind equals: #coldGeneric.
	self assert: sim stack size equals: 2.

	"Sub & underflow"
	sim resetStack; push: (self smi: minSmi); push: (self smi: 1).
	self assert: (sim runHandler: #bcSendSub) kind equals: #coldGeneric.

	"Mul normal, int32 boundary, and 61-bit overflow"
	sim resetStack; push: (self smi: -7); push: (self smi: 6).
	self assert: (sim runHandler: #bcSendMul) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: -42).

	sim resetStack; push: (self smi: (1 bitShift: 30)); push: (self smi: (1 bitShift: 30)).
	self assert: (sim runHandler: #bcSendMul) kind equals: #coldGeneric.

	"Exact div vs inexact div"
	sim resetStack; push: (self smi: 42); push: (self smi: 6).
	self assert: (sim runHandler: #bcSendDiv) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 7).

	sim resetStack; push: (self smi: 43); push: (self smi: 6).
	self assert: (sim runHandler: #bcSendDiv) kind equals: #coldGeneric.

	"Mod & intdiv: both 32-bit fast path (< 2^32) and 64-bit path (>= 2^32)"
	sim resetStack; push: (self smi: 100); push: (self smi: 7).
	self assert: (sim runHandler: #bcSendMod) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: 2).

	big1 := (1 bitShift: 40) + 17.
	big2 := (1 bitShift: 33) + 3.
	sim resetStack; push: (self smi: big1); push: (self smi: big2).
	self assert: (sim runHandler: #bcSendMod) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: (big1 \\ big2)).

	sim resetStack; push: (self smi: big1); push: (self smi: big2).
	self assert: (sim runHandler: #bcSendIntdiv) kind equals: #dispatchNext.
	self assert: sim stackTop equals: (self smi: (big1 // big2))
]
