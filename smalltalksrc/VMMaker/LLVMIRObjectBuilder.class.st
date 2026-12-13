"
Spur64 object builder for LLVMIRBytecodeSimulator.

Constructs real Spur64 object headers, 255-slot overflow headers, ByteString
odd-format bits, forwarding pointers, class table pages, CompiledMethods,
Associations, Contexts, Points, and BoxedFloat64s inside OldSpace, NewSpace,
or PermSpace.
"
Class {
	#name : 'LLVMIRObjectBuilder',
	#superclass : 'Object',
	#instVars : [
		'memory',
		'oldCursor',
		'newCursor',
		'permCursor'
	],
	#pools : [
		'LLVMIRSpur64Constants'
	],
	#category : 'VMMaker-LLVMIR-Simulation',
	#package : 'VMMaker',
	#tag : 'LLVMIR-Simulation'
}

{ #category : 'instance creation' }
LLVMIRObjectBuilder class >> on: aSimulatedMemory [

	LLVMIRSpur64Constants initialize.
	^ self new
		memory: aSimulatedMemory;
		yourself
]

{ #category : 'allocation' }
LLVMIRObjectBuilder >> allocBytes: byteCount inSpace: spaceSymbol [
	| aligned addr |
	aligned := (byteCount + 7) bitAnd: -8.
	spaceSymbol == #new ifTrue: [
		addr := newCursor.
		newCursor := newCursor + aligned.
		^ addr ].
	spaceSymbol == #perm ifTrue: [
		addr := permCursor.
		permCursor := permCursor + aligned.
		^ addr ].
	addr := oldCursor.
	oldCursor := oldCursor + aligned.
	^ addr
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildArray: slotValues inSpace: spaceSymbol [

	^ self
		  buildObjectWithClassIndex: SPUR_CLASS_ARRAY_IDX
		  format: 2
		  slots: slotValues
		  flags: 0
		  inSpace: spaceSymbol
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildAssociationKey: keyOop value: valOop inSpace: spaceSymbol [

	^ self
		  buildObjectWithClassIndex: 60
		  format: 1
		  slots: { keyOop. valOop }
		  flags: 0
		  inSpace: spaceSymbol
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildBoxedFloat: aFloat inSpace: spaceSymbol [

	| oop bits |
	bits := LLVMIRFloatBits bitsFromDouble: aFloat.
	oop := self
		buildObjectWithClassIndex: SPUR_CLASS_FLOAT_IDX
		format: 10
		slots: { bits }
		flags: 0
		inSpace: spaceSymbol.
	^ oop
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildByteArray: aByteArray inSpace: spaceSymbol [

	^ self
		  buildBytesObjectWithClassIndex: SPUR_CLASS_BYTEARRAY_IDX
		  bytes: aByteArray
		  flags: 0
		  inSpace: spaceSymbol
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildByteString: aString inSpace: spaceSymbol [

	^ self
		  buildBytesObjectWithClassIndex: SPUR_CLASS_BYTESTRING_IDX
		  bytes: aString asByteArray
		  flags: 0
		  inSpace: spaceSymbol
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildBytesObjectWithClassIndex: classIdx bytes: aByteArray flags: extraFlags inSpace: spaceSymbol [

	| byteLen wordSlots odd fmt hdr oop allocSlots |
	byteLen := aByteArray size.
	wordSlots := (byteLen + 7) // 8.
	odd := (wordSlots * 8) - byteLen.
	fmt := SPUR_FMT_FIRST_BYTE + odd.
	allocSlots := wordSlots max: 1.
	wordSlots >= 255
		ifTrue: [
			| base |
			base := self allocBytes: 16 + (allocSlots * 8) inSpace: spaceSymbol.
			memory stq: base off: 0 val: ((16rFF bitShift: 56) bitOr: wordSlots).
			oop := base + 8.
			hdr := ((255 bitShift: SPUR_NUM_SLOTS_SHIFT)
				bitOr: ((fmt bitShift: SPUR_FORMAT_SHIFT)
				bitOr: (classIdx bitOr: extraFlags))).
			memory stq: oop off: 0 val: hdr ]
		ifFalse: [
			oop := self allocBytes: 8 + (allocSlots * 8) inSpace: spaceSymbol.
			hdr := ((wordSlots bitShift: SPUR_NUM_SLOTS_SHIFT)
				bitOr: ((fmt bitShift: SPUR_FORMAT_SHIFT)
				bitOr: (classIdx bitOr: extraFlags))).
			memory stq: oop off: 0 val: hdr ].
	0 to: byteLen - 1 do: [ :i |
		memory stb: oop off: SPUR_BASE_HEADER_SIZE + i val: (aByteArray at: i + 1) ].
	^ oop
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildClassWithSuperclass: superOop identityHash: classTag inSpace: spaceSymbol [
	"Build a Behavior/Class object with superclass at slot 0 (+8) and identityHash in header high word (+4)."

	| oop hdr |
	oop := self allocBytes: 8 + (3 * 8) inSpace: spaceSymbol.
	hdr := ((3 bitShift: SPUR_NUM_SLOTS_SHIFT)
		bitOr: ((classTag bitAnd: SPUR_CLASS_INDEX_MASK) bitShift: 32))
		bitOr: ((1 bitShift: SPUR_FORMAT_SHIFT) bitOr: 70).
	memory stq: oop off: 0 val: hdr.
	memory stq: oop off: 8 val: (superOop bitAnd: 16rFFFFFFFFFFFFFFFF).
	^ oop
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildCompiledCodeWithHeader: headerOop literals: litOops inSpace: spaceSymbol [
	"Build a CompiledMethod or CompiledBlock with headerOop at +8 and literals at +16, +24, ..."

	| slots oop |
	slots := { headerOop } , litOops.
	oop := self
		buildObjectWithClassIndex: 62
		format: SPUR_FMT_FIRST_METHOD
		slots: slots
		flags: 0
		inSpace: spaceSymbol.
	^ oop
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildForwarderWithClassIndex: fwdClassIdx inSpace: spaceSymbol [
	"Build a Spur64 forwarder (classIndex 8 = SPUR_FWD_PUN, or 0)."

	^ self
		  buildObjectWithClassIndex: fwdClassIdx
		  format: 0
		  slots: #(0)
		  flags: 0
		  inSpace: spaceSymbol
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildHiddenRootsWithClassMap: aDictionary [
	"Build a real Spur64 2-level class table rooted at hiddenRootsObj."

	| pages maxMajor roots |
	maxMajor := 0.
	aDictionary keysDo: [ :ci |
		maxMajor := maxMajor max: (ci bitShift: SPUR_CLASS_TABLE_MAJOR_SHIFT negated) ].
	pages := Array new: maxMajor + 1.
	0 to: maxMajor do: [ :maj |
		| pageSlots |
		pageSlots := Array new: 1024 withAll: 0.
		aDictionary keysAndValuesDo: [ :ci :clsOop |
			(ci bitShift: SPUR_CLASS_TABLE_MAJOR_SHIFT negated) = maj ifTrue: [
				pageSlots at: (ci bitAnd: SPUR_CLASS_TABLE_MINOR_MASK) + 1 put: clsOop ] ].
		pages at: maj + 1 put: (self buildArray: pageSlots inSpace: #old) ].
	roots := self buildArray: pages inSpace: #old.
	^ roots
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildObjectWithClassIndex: classIdx format: fmt slots: slotValues flags: extraFlags inSpace: spaceSymbol [

	| n allocSlots oop hdr |
	n := slotValues size.
	allocSlots := n max: 1.
	n >= 255
		ifTrue: [
			| base |
			base := self allocBytes: 16 + (allocSlots * 8) inSpace: spaceSymbol.
			memory stq: base off: 0 val: ((16rFF bitShift: 56) bitOr: n).
			oop := base + 8.
			hdr := ((255 bitShift: SPUR_NUM_SLOTS_SHIFT)
				bitOr: ((fmt bitShift: SPUR_FORMAT_SHIFT)
				bitOr: (classIdx bitOr: extraFlags))).
			memory stq: oop off: 0 val: hdr ]
		ifFalse: [
			oop := self allocBytes: 8 + (allocSlots * 8) inSpace: spaceSymbol.
			hdr := ((n bitShift: SPUR_NUM_SLOTS_SHIFT)
				bitOr: ((fmt bitShift: SPUR_FORMAT_SHIFT)
				bitOr: (classIdx bitOr: extraFlags))).
			memory stq: oop off: 0 val: hdr ].
	0 to: n - 1 do: [ :i |
		memory
			stq: oop
			off: SPUR_BASE_HEADER_SIZE + (i * 8)
			val: ((slotValues at: i + 1) bitAnd: 16rFFFFFFFFFFFFFFFF) ].
	^ oop
]

{ #category : 'building' }
LLVMIRObjectBuilder >> buildOverflowHeaderObjectWithClassIndex: classIdx format: fmt declaredSlots: declaredCount inSpace: spaceSymbol [
	"Build a Spur64 object with 255 in byte 7 and overflow word (0xFF<<56 | declaredCount) at -8."

	| base oop hdr |
	base := self allocBytes: 32 inSpace: spaceSymbol.
	memory stq: base off: 0 val: ((16rFF bitShift: 56) bitOr: declaredCount).
	oop := base + 8.
	hdr := ((255 bitShift: SPUR_NUM_SLOTS_SHIFT)
		bitOr: ((fmt bitShift: SPUR_FORMAT_SHIFT)
		bitOr: classIdx)).
	memory stq: oop off: 0 val: hdr.
	^ oop
]

{ #category : 'initialization' }
LLVMIRObjectBuilder >> initialize [

	super initialize.
	oldCursor := 16r10000000.
	newCursor := 16r00100000.
	permCursor := SPUR_PERM_SPACE_START
]

{ #category : 'accessing' }
LLVMIRObjectBuilder >> memory: aSimulatedMemory [

	memory := aSimulatedMemory
]

{ #category : 'accessing' }
LLVMIRObjectBuilder >> newCursor [

	^ newCursor
]

{ #category : 'accessing' }
LLVMIRObjectBuilder >> oldCursor [

	^ oldCursor
]

{ #category : 'accessing' }
LLVMIRObjectBuilder >> permCursor [

	^ permCursor
]
