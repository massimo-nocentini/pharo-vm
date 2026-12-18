"
Executable Smalltalk simulator for LLVMIRBytecodes.

Implements every `vm_*` intrinsic over a simulated Spur64 heap, expression
stack, StackPage frame, AtCache, and bytecode stream so all 126 authored
Smalltalk bytecode handlers can be stepped, inspected, and unit-tested
directly inside Pharo.

Also enforces key VM invariants automatically on every handler invocation:
  - Exactly one terminating continuation is invoked and returned verbatim.
  - Design Invariant 3: cold/fallback exits perform zero prior stack/heap/temp
    mutations or successful Eden allocations (`vm_stack_flush` is allowed).
  - `*_dyn` stack ops are only called after `vm_stack_flush`.
  - Pass-2 intrinsics are only called in `#pass2` mode.
"
Class {
	#name : 'LLVMIRBytecodeSimulator',
	#superclass : 'LLVMIRBytecodes',
	#instVars : [
		'memory',
		'builder',
		'mode',
		'stack',
		'flushed',
		'receiver',
		'method',
		'methodHeader',
		'literals',
		'temps',
		'fpTemps',
		'frameHasContext',
		'frameContext',
		'immSlot',
		'bytecodeBytes',
		'ipOffset',
		'immI32',
		'immI321',
		'nilObj',
		'trueObj',
		'falseObj',
		'hiddenRootsObj',
		'specialSelectors',
		'specialNargs',
		'atCache',
		'freeStart',
		'scavengeThreshold',
		'spaceMaskToUse',
		'oldSpaceMask',
		'newSpaceMask',
		'newSpaceStart',
		'permSpaceStart',
		'pointHeader',
		'trace',
		'mutated',
		'continuation'
	],
	#category : 'VMMaker-LLVMIR-Simulation',
	#package : 'VMMaker',
	#tag : 'LLVMIR-Simulation'
}

{ #category : 'instance creation' }
LLVMIRBytecodeSimulator class >> new [

	LLVMIRSpur64Constants initialize.
	^ super new
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> atCache [

	^ atCache
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> builder [

	^ builder
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> bytecodeBytes: aByteArray [

	bytecodeBytes := aByteArray.
	ipOffset := 0
]

{ #category : 'type checks' }
LLVMIRBytecodeSimulator >> checkInt32: val [

	self assert: (val isInteger and: [ val >= -2147483648 and: [ val <= 2147483647 ] ]).
	^ val
]

{ #category : 'type checks' }
LLVMIRBytecodeSimulator >> checkInt64: val [

	self assert: (val isInteger and: [ val >= -9223372036854775808 and: [ val <= 9223372036854775807 ] ]).
	^ val
]

{ #category : 'type checks' }
LLVMIRBytecodeSimulator >> checkOop: val [

	^ self checkInt64: val
]

{ #category : 'type checks' }
LLVMIRBytecodeSimulator >> checkPass2Only: intrinsicName [

	self assert: mode == #pass2 description: intrinsicName , ' requires #pass2 mode'
]

{ #category : 'type checks' }
LLVMIRBytecodeSimulator >> checkUint32: val [

	self assert: (val isInteger and: [ val >= 0 and: [ val <= 16rFFFFFFFF ] ]).
	^ val
]

{ #category : 'type checks' }
LLVMIRBytecodeSimulator >> checkUint64: val [

	self assert: (val isInteger and: [ val >= 0 and: [ val <= 16rFFFFFFFFFFFFFFFF ] ]).
	^ val
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> falseObj [

	^ falseObj
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> fpTemps [

	^ fpTemps
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> frameContext: anOop [

	frameContext := anOop
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> frameHasContext: aBoolean [

	frameHasContext := aBoolean
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> freeStart [

	^ freeStart
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> freeStart: anAddress [

	freeStart := anAddress
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> hiddenRootsObj: anOop [

	hiddenRootsObj := anOop
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> immI321: anInt64 [

	immI321 := anInt64
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> immI32: anInt64 [

	immI32 := anInt64
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> immSlot: anInteger [

	immSlot := anInteger
]

{ #category : 'initialization' }
LLVMIRBytecodeSimulator >> initialize [

	super initialize.
	memory := LLVMIRSimulatedMemory new.
	memory addRegionAt: 16r00100000 size: 16r100000. "1 MB NewSpace / Eden"
	memory addRegionAt: 16r10000000 size: 16r100000. "1 MB OldSpace"
	memory addRegionAt: SPUR_PERM_SPACE_START size: 16r40000. "256 KB PermSpace"
	builder := LLVMIRObjectBuilder on: memory.

	mode := #pass1Tos1.
	stack := OrderedCollection new.
	flushed := false.
	temps := Array new: 32 withAll: 0.
	fpTemps := Dictionary new.
	literals := Array new: 32 withAll: 0.
	bytecodeBytes := ByteArray new: 16.
	ipOffset := 0.
	immSlot := 0.
	immI32 := 0.
	immI321 := 0.
	frameHasContext := false.
	frameContext := 0.
	method := 0.
	methodHeader := 0.

	nilObj := builder buildObjectWithClassIndex: 1 format: 0 slots: #() flags: 0 inSpace: #old.
	falseObj := builder buildObjectWithClassIndex: 2 format: 0 slots: #() flags: 0 inSpace: #old.
	trueObj := builder buildObjectWithClassIndex: 3 format: 0 slots: #() flags: 0 inSpace: #old.
	receiver := nilObj.
	hiddenRootsObj := 0.

	specialSelectors := (0 to: 31) collect: [ :idx |
		builder buildByteString: 'sp' , idx asString inSpace: #old ].
	"Exact Pharo Spur64 specialSelector arg counts (indices 0..31)."
	specialNargs := #(1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 2 0 0 1 0 1 0 1 0 1 1 0 1 0 0).
	"AtCacheTotalSize + 1 (513 words) matching StackInterpreter so index 252 + field 4 is in bounds."
	atCache := Array new: 513 withAll: 0.

	"Spur64 space masks matching runtime_bridge.inc / LLVMPass1HandlerLowerer"
	spaceMaskToUse := 16rFF000000.
	oldSpaceMask := 16r10000000.
	newSpaceMask := 16r00000000.
	newSpaceStart := 16r00100000.
	permSpaceStart := SPUR_PERM_SPACE_START.
	freeStart := 16r00180000.
	scavengeThreshold := 16r001F0000.
	pointHeader := (2 bitShift: SPUR_NUM_SLOTS_SHIFT) bitOr: ((1 bitShift: SPUR_FORMAT_SHIFT) bitOr: 54).

	trace := OrderedCollection new.
	mutated := false.
	continuation := nil
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> installAtCacheFor: rcvr size: size fmt: fmt fixedFields: ff isPut: isPut [

	| baseIdx |
	baseIdx := ((rcvr bitShift: -1) bitAnd: 252) + (isPut = 1 ifTrue: [ 256 ] ifFalse: [ 0 ]).
	atCache at: baseIdx + 2 put: (rcvr bitAnd: 16rFFFFFFFFFFFFFFFF).
	atCache at: baseIdx + 3 put: size.
	atCache at: baseIdx + 4 put: fmt.
	atCache at: baseIdx + 5 put: ff
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> literals: anArray [

	literals := anArray
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> memory [

	^ memory
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> method: methodOop header: headerU64 [

	method := methodOop.
	methodHeader := headerU64
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> mode: aSymbol [
	"One of #pass1Tos0, #pass1Tos1, #pass2."

	self assert: (#(#pass1Tos0 #pass1Tos1 #pass2) includes: aSymbol).
	mode := aSymbol
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> nilObj [

	^ nilObj
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> pointHeader [

	^ pointHeader
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> pointHeader: aUint64 [

	pointHeader := aUint64
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> push: anOop [

	stack addLast: (self checkOop: anOop)
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> receiver: anOop [

	receiver := anOop
]

{ #category : 'private' }
LLVMIRBytecodeSimulator >> record: nameString args: argArray result: resultVal [

	trace add: (LLVMIRTraceEvent name: nameString arguments: argArray result: resultVal).
	^ resultVal
]

{ #category : 'private' }
LLVMIRBytecodeSimulator >> recordTerminator: kindSymbol args: argArray [

	self assert: continuation isNil description: 'Handler invoked more than one terminating intrinsic'.
	continuation := LLVMIRContinuation kind: kindSymbol arguments: argArray.
	self record: kindSymbol asString args: argArray result: continuation.
	^ continuation
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> resetStack [

	stack removeAll.
	trace removeAll.
	mutated := false.
	flushed := false.
	continuation := nil
]

{ #category : 'execution' }
LLVMIRBytecodeSimulator >> runHandler: aSelector [
	"Execute a single LLVMIRBytecodes handler and enforce all simulation invariants."

	| ret mutatingEvents |
	trace := OrderedCollection new.
	mutated := false.
	flushed := false.
	continuation := nil.

	ret := self perform: aSelector.

	self assert: continuation notNil description: aSelector asString , ' did not invoke a terminating intrinsic'.
	self assert: ret == continuation description: aSelector asString , ' did not return its terminating continuation'.

	mutatingEvents := trace select: [ :ev |
		(#('vm_stack_push' 'vm_stack_pop' 'vm_stack_drop' 'vm_stack_drop_dyn'
		   'vm_stack_replace_top' 'vm_mem_stq' 'vm_mem_stb'
		   'vm_set_temp' 'vm_set_temp_dyn' 'vm_set_temp_fp_off') includes: ev name)
			or: [ ev name = 'vm_alloc_eden_try' and: [ ev result ~= 0 ] ] ].

	"Design Invariant 3: cold fallbacks & send fallbacks must not mutate stack/heap/temps/Eden before bailing out."
	continuation isColdOrFallback ifTrue: [
		continuation kind == #coldFloatBox
			ifTrue: [
				"coldFloatBox legitimately pops its 2 float operands before boxing; zero other mutations allowed."
				self assert: (mutatingEvents size = 1
					and: [ mutatingEvents first name = 'vm_stack_drop'
					and: [ mutatingEvents first arguments = #(2) ] ])
					description: aSelector asString , ' unexpected mutations before coldFloatBox: ' , mutatingEvents printString ]
			ifFalse: [
				self assert: mutatingEvents isEmpty
					description: aSelector asString , ' mutated state before cold fallback ' , continuation printString ] ].

	continuation isSendFallback ifTrue: [
		(#(#bcFusedPushRcvrSendPic0 #bcFusedPushTempSendPic0) includes: aSelector)
			ifTrue: [
				self assert: (mutatingEvents size = 1 and: [ mutatingEvents first name = 'vm_stack_push' ])
					description: aSelector asString , ' unexpected mutations before fused push+sendPic' ]
			ifFalse: [
				self assert: mutatingEvents isEmpty
					description: aSelector asString , ' mutated state before send fallback ' , continuation printString ] ].

	^ continuation
]

{ #category : 'configuration' }
LLVMIRBytecodeSimulator >> scavengeThreshold: anAddress [

	scavengeThreshold := anAddress
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> specialSelectorAt: zeroBasedIdx [

	^ specialSelectors at: zeroBasedIdx + 1
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> stack [

	^ stack
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> stackTop [

	^ stack last
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> temps [

	^ temps
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> trace [

	^ trace
]

{ #category : 'accessing' }
LLVMIRBytecodeSimulator >> trueObj [

	^ trueObj
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmAllocEdenTry: bytes headroom: headroom [

	| b h nfs chk res |
	b := self checkUint64: bytes.
	h := self checkUint64: headroom.
	self assert: builder newCursor <= freeStart description: 'Simulated Eden overlaps builder new-space objects'.
	nfs := freeStart + b.
	chk := nfs + h.
	chk <= scavengeThreshold
		ifTrue: [
			res := freeStart.
			freeStart := nfs.
			mutated := true ]
		ifFalse: [ res := 0 ].
	^ self record: 'vm_alloc_eden_try' args: { b. h } result: res
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmAtCacheEntry: rcvr isPut: isPut [

	| r p baseIdx |
	r := self checkOop: rcvr.
	p := self checkUint32: isPut.
	baseIdx := (((self u64: r) bitShift: -1) bitAnd: 252) + (p = 1 ifTrue: [ 256 ] ifFalse: [ 0 ]).
	self record: 'vm_at_cache_entry' args: { r. p } result: baseIdx.
	^ LLVMIRAtCacheView words: atCache baseWordIndex: baseIdx
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmBranchBackRel: delta byteLen: byteLen [

	^ self recordTerminator: #branchBackRel args: { self checkInt32: delta. self checkUint32: byteLen }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmBranchCondI1: takeBranch [

	self checkPass2Only: 'vm_branch_cond_i1'.
	^ self recordTerminator: #branchCondI1 args: { self checkUint32: takeBranch }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmBranchIfFalse: cond delta: delta byteLen: byteLen [

	^ self recordTerminator: #branchIfFalse args: { self checkOop: cond. self checkInt32: delta. self checkUint32: byteLen }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmBranchIfTrue: cond delta: delta byteLen: byteLen [

	^ self recordTerminator: #branchIfTrue args: { self checkOop: cond. self checkInt32: delta. self checkUint32: byteLen }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmBranchRel: delta byteLen: byteLen [

	^ self recordTerminator: #branchRel args: { self checkInt32: delta. self checkUint32: byteLen }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmCmpBranchOrPush: condBool byteLen: byteLen [

	^ self recordTerminator: #cmpBranchOrPush args: { self checkUint32: condBool. self checkUint32: byteLen }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmColdArithMixed [

	^ self recordTerminator: #coldArithMixed args: #()
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmColdContextIvar: idx [

	^ self recordTerminator: #coldContextIvar args: { self checkUint32: idx }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmColdFloatBox: val [

	self assert: val isFloat.
	^ self recordTerminator: #coldFloatBox args: { val }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmColdGeneric [

	^ self recordTerminator: #coldGeneric args: #()
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmColdMarryForClosure: numCopied [

	^ self recordTerminator: #coldMarryForClosure args: { self checkUint32: numCopied }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmColdMarryThisContext [

	^ self recordTerminator: #coldMarryThisContext args: #()
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmDispatchNext: byteLen [

	^ self recordTerminator: #dispatchNext args: { self checkUint32: byteLen }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmFalse [

	^ self record: 'vm_false' args: #() result: falseObj
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmFrameContext [

	^ self record: 'vm_frame_context' args: #() result: frameContext
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmFrameHasContext [

	^ self record: 'vm_frame_has_context' args: #() result: (frameHasContext ifTrue: [ 1 ] ifFalse: [ 0 ])
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmGetMethod [

	^ self record: 'vm_get_method' args: #() result: method
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmGetReceiver [

	^ self record: 'vm_get_receiver' args: #() result: receiver
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmGetTemp: idx [

	| i val |
	i := self checkUint32: idx.
	val := temps at: i + 1.
	^ self record: 'vm_get_temp' args: { i } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmGetTempDyn: idx [

	| i val |
	i := self checkUint32: idx.
	val := temps at: i + 1.
	^ self record: 'vm_get_temp_dyn' args: { i } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmGetTempFpOff: fpOff [

	| off val |
	self checkPass2Only: 'vm_get_temp_fp_off'.
	off := self checkInt64: fpOff.
	val := fpTemps at: off.
	^ self record: 'vm_get_temp_fp_off' args: { off } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmHasTos [

	| res |
	res := mode == #pass1Tos1 ifTrue: [ 1 ] ifFalse: [ 0 ].
	^ self record: 'vm_has_tos' args: #() result: res
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmHiddenRoots [

	^ self record: 'vm_hidden_roots' args: #() result: hiddenRootsObj
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmImmI32 [

	self checkPass2Only: 'vm_imm_i32'.
	^ self record: 'vm_imm_i32' args: #() result: (self checkInt32: immI32)
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmImmI321 [

	self checkPass2Only: 'vm_imm_i32_1'.
	^ self record: 'vm_imm_i32_1' args: #() result: (self checkInt32: immI321)
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmImmI8: offset [

	| off b signed |
	off := self checkUint32: offset.
	b := bytecodeBytes at: ipOffset + off + 1.
	signed := b >= 128 ifTrue: [ b - 256 ] ifFalse: [ b ].
	^ self record: 'vm_imm_i8' args: { off } result: signed
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmImmSlot [

	^ self record: 'vm_imm_slot' args: #() result: (self checkUint32: immSlot)
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmImmU8: offset [

	| off b |
	off := self checkUint32: offset.
	b := bytecodeBytes at: ipOffset + off + 1.
	^ self record: 'vm_imm_u8' args: { off } result: b
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmMemLdbu: base off: byteOff [

	| b o val |
	b := self checkOop: base.
	o := self checkInt64: byteOff.
	val := memory ldbu: b off: o.
	^ self record: 'vm_mem_ldbu' args: { b. o } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmMemLdq: base off: byteOff [

	| b o val |
	b := self checkOop: base.
	o := self checkInt64: byteOff.
	val := memory ldq: b off: o.
	^ self record: 'vm_mem_ldq' args: { b. o } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmMemLdw: base off: byteOff [

	| b o val |
	b := self checkOop: base.
	o := self checkInt64: byteOff.
	val := memory ldw: b off: o.
	^ self record: 'vm_mem_ldw' args: { b. o } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmMemStb: base off: byteOff val: val [

	| b o v |
	b := self checkOop: base.
	o := self checkInt64: byteOff.
	v := self checkUint32: val.
	memory stb: b off: o val: v.
	mutated := true.
	self record: 'vm_mem_stb' args: { b. o. v } result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmMemStq: base off: byteOff val: val [

	| b o v |
	b := self checkOop: base.
	o := self checkInt64: byteOff.
	v := self checkUint64: val.
	memory stq: b off: o val: v.
	mutated := true.
	self record: 'vm_mem_stq' args: { b. o. v } result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmNeedsWriteBarrier: rcvr headerLo: headerLo val: val [
	"Exact match to LLVMPass1HandlerLowerer (vm_needs_write_barrier lowering)."

	| r h v rU vU needs |
	r := self checkOop: rcvr.
	h := self checkUint32: headerLo.
	v := self checkOop: val.
	rU := self u64: r.
	vU := self u64: v.
	needs := (vU bitAnd: 7) = 0 and: [
		rU >= permSpaceStart or: [
			((rU bitAnd: spaceMaskToUse) = oldSpaceMask)
				and: [ ((vU bitAnd: spaceMaskToUse) = newSpaceMask)
				and: [ vU >= newSpaceStart
				and: [ (h bitAnd: SPUR_REMEMBERED_BIT) = 0 ] ] ] ] ].
	^ self record: 'vm_needs_write_barrier' args: { r. h. v } result: (needs ifTrue: [ 1 ] ifFalse: [ 0 ])
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmNil [

	^ self record: 'vm_nil' args: #() result: nilObj
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmPeekNextOp [

	| res |
	res := mode == #pass2
		ifTrue: [ 0 ]
		ifFalse: [ bytecodeBytes at: ipOffset + 2 ifAbsent: [ 0 ] ].
	^ self record: 'vm_peek_next_op' args: #() result: res
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmPointHeader [

	^ self record: 'vm_point_header' args: #() result: pointHeader
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmReadLiteral: idx [

	| i val |
	i := self checkUint32: idx.
	val := literals at: i + 1.
	^ self record: 'vm_read_literal' args: { i } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmReadMethodHeader [

	^ self record: 'vm_read_method_header' args: #() result: methodHeader
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmReturnBlock: val [

	^ self recordTerminator: #returnBlock args: { self checkOop: val }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmReturnMethod: val [

	^ self recordTerminator: #returnMethod args: { self checkOop: val }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSendClosureValue: nargs byteLen: byteLen [

	^ self recordTerminator: #sendClosureValue args: { self checkUint32: nargs. self checkUint32: byteLen }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSendPic: nargs [

	self checkPass2Only: 'vm_send_pic'.
	^ self recordTerminator: #sendPic args: { self checkUint32: nargs }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSendPicSpecial: nargs [

	self checkPass2Only: 'vm_send_pic_special'.
	^ self recordTerminator: #sendPicSpecial args: { self checkUint32: nargs }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSendSelector: selector nargs: nargs byteLen: byteLen [

	^ self recordTerminator: #sendSelector args: { self checkOop: selector. self checkUint32: nargs. self checkUint32: byteLen }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSendSuper: selector superClassTag: superClassTag nargs: nargs byteLen: byteLen [

	^ self recordTerminator: #sendSuper args: { self checkOop: selector. self checkUint32: superClassTag. self checkUint32: nargs. self checkUint32: byteLen }
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSetTemp: idx val: val [

	| i v |
	i := self checkUint32: idx.
	v := self checkOop: val.
	temps at: i + 1 put: v.
	mutated := true.
	self record: 'vm_set_temp' args: { i. v } result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSetTempDyn: idx val: val [

	| i v |
	i := self checkUint32: idx.
	v := self checkOop: val.
	temps at: i + 1 put: v.
	mutated := true.
	self record: 'vm_set_temp_dyn' args: { i. v } result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSetTempFpOff: fpOff val: val [

	| off v |
	self checkPass2Only: 'vm_set_temp_fp_off'.
	off := self checkInt64: fpOff.
	v := self checkOop: val.
	fpTemps at: off put: v.
	mutated := true.
	self record: 'vm_set_temp_fp_off' args: { off. v } result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSpecialNargs: idx [

	| i val |
	i := self checkUint32: idx.
	val := specialNargs at: i + 1.
	^ self record: 'vm_special_nargs' args: { i } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmSpecialSelector: idx [

	| i val |
	i := self checkUint32: idx.
	val := specialSelectors at: i + 1.
	^ self record: 'vm_special_selector' args: { i } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmStackDrop: count [

	| c |
	c := self checkUint32: count.
	self assert: stack size >= c.
	c timesRepeat: [ stack removeLast ].
	mutated := true.
	self record: 'vm_stack_drop' args: { c } result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmStackDropDyn: count [

	| c |
	self assert: flushed description: 'vm_stack_drop_dyn requires prior vm_stack_flush'.
	c := self checkUint32: count.
	self assert: stack size >= c.
	c timesRepeat: [ stack removeLast ].
	mutated := true.
	self record: 'vm_stack_drop_dyn' args: { c } result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmStackFlush [

	flushed := true.
	self record: 'vm_stack_flush' args: #() result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmStackPeek: depth [

	| d val |
	d := self checkUint32: depth.
	val := stack at: stack size - d.
	^ self record: 'vm_stack_peek' args: { d } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmStackPeekDyn: depth [

	| d val |
	self assert: flushed description: 'vm_stack_peek_dyn requires prior vm_stack_flush'.
	d := self checkUint32: depth.
	val := stack at: stack size - d.
	^ self record: 'vm_stack_peek_dyn' args: { d } result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmStackPop [

	| val |
	val := stack removeLast.
	mutated := true.
	^ self record: 'vm_stack_pop' args: #() result: val
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmStackPush: value [

	| v |
	v := self checkOop: value.
	stack addLast: v.
	mutated := true.
	self record: 'vm_stack_push' args: { v } result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmStackReplaceTop: value [

	| v |
	v := self checkOop: value.
	stack at: stack size put: v.
	mutated := true.
	self record: 'vm_stack_replace_top' args: { v } result: nil
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmTrue [

	^ self record: 'vm_true' args: #() result: trueObj
]

{ #category : 'vm intrinsics' }
LLVMIRBytecodeSimulator >> vmTryFusePushOneAdd [

	| nextOp res |
	res := 0.
	mode == #pass1Tos1 ifTrue: [
		nextOp := bytecodeBytes at: ipOffset + 2 ifAbsent: [ 0 ].
		(nextOp = 96 or: [ nextOp = 97 ]) ifTrue: [ res := nextOp ] ].
	^ self record: 'vm_try_fuse_push_one_add' args: #() result: res
]
