"
I check that pinning a selector ByteSymbol (SpurMemoryManager>>#pinObject:)
updates CogMethod and ClosedPIC headers immediately via BecameSymbolFlag so
that a subsequent primitiveFlushCacheBySelector / Cogit>>#unlinkSendsOf:isMNUSelector:
with the new pinned selector unlinks inline sends and frees ClosedPICs instead
of silently leaving stale machine-code dispatch behind.
"
Class {
	#name : 'VMPinnedSymbolCogitTest',
	#superclass : 'VMPrimitiveCallAbstractTest',
	#instVars : [
		'roots'
	],
	#category : 'VMMakerTests-JitTests',
	#package : 'VMMakerTests',
	#tag : 'JitTests'
}

{ #category : 'running' }
VMPinnedSymbolCogitTest >> generateCaptureCStackPointers [
	"The tests read and patch machine code but never run it"

	^ false
]

{ #category : 'running' }
VMPinnedSymbolCogitTest >> initializationOptions [

	^ super initializationOptions , { #ProcessorClass . DummyProcessor. #CloneOnGC. false. #CloneOnScavenge. false }
]

{ #category : 'running' }
VMPinnedSymbolCogitTest >> jitOptions [

	^ super jitOptions
		  at: #ProcessorClass put: DummyProcessor;
		  at: #CloneOnGC put: false;
		  at: #CloneOnScavenge put: false;
		  yourself
]

{ #category : 'helpers' }
VMPinnedSymbolCogitTest >> jitMethod: aHostCompiledMethod selector: aSelectorOop [
	| cogMethod methodOop |
	cogMethod := super jitMethod: aHostCompiledMethod selector: aSelectorOop.
	methodOop := cogMethod methodObject.
	1 to: (memory literalCountOf: methodOop) do: [ :i | | literal |
		literal := memory fetchPointer: i ofObject: methodOop.
		((memory isNonImmediate: literal) and: [ memory isBytes: literal ]) ifTrue: [
			memory setClassIndexOf: literal to: (memory rawHashBitsOf: (self kept: 7)) ] ].
	^ cogMethod
]

{ #category : 'helpers' }
VMPinnedSymbolCogitTest >> keep: anOop at: anIndex [
	memory storePointer: anIndex ofObject: roots withValue: anOop
]

{ #category : 'helpers' }
VMPinnedSymbolCogitTest >> kept: anIndex [
	^ memory fetchPointer: anIndex ofObject: self keptObjectInVMVariable2
]

{ #category : 'helpers' }
VMPinnedSymbolCogitTest >> linkSendIn: callerCogMethod to: calleeCogMethod receiver: receiver [
	| sendSite |
	cogit sendSitesIn: callerCogMethod do: [ :annotation :mcpc |
		self assert: sendSite isNil.
		sendSite := mcpc ].
	self assert: (cogit backEnd callTargetFromReturnAddress: sendSite) equals: sendTrampolineAddress.
	cogit
		linkSendAt: sendSite
		in: callerCogMethod
		to: calleeCogMethod
		offset: cogit entryOffset
		receiver: receiver.
	^ sendSite
]

{ #category : 'helpers' }
VMPinnedSymbolCogitTest >> newClassWithSlots: numSlots [
	| class |
	class := self newClassInOldSpaceWithSlots: numSlots instSpec: memory nonIndexablePointerFormat.
	memory ensureBehaviorHash: class.
	^ class
]

{ #category : 'helpers' }
VMPinnedSymbolCogitTest >> newInstanceOf: aClass slots: numSlots [
	^ self
		  newObjectWithSlots: numSlots
		  format: memory nonIndexablePointerFormat
		  classIndex: (memory rawHashBitsOf: aClass)
]

{ #category : 'helpers' }
VMPinnedSymbolCogitTest >> newYoungByteSymbol [
	^ self
		  newObjectWithSlots: 1
		  format: memory firstByteFormat
		  classIndex: (memory rawHashBitsOf: (self kept: 7))
]

{ #category : 'running' }
VMPinnedSymbolCogitTest >> setUp [
	| specialSelectors dnuSym |
	super setUp.
	self createBaseFrame.
	self setUpScheduler.
	self setContextClassIntoClassTable.
	self initializeOldSpaceForFullGC.
	roots := self newOldSpaceObjectWithSlots: 8.
	memory fillObj: roots numSlots: 8 with: memory nilObject.
	self keepObjectInVMVariable2: roots.
	self keep: (self newClassInOldSpaceWithSlots: 0 instSpec: memory firstByteFormat) at: 7.
	memory ensureBehaviorHash: (self kept: 7).
	dnuSym := self
		newOldSpaceObjectWithSlots: 1
		format: memory firstByteFormat
		classIndex: (memory rawHashBitsOf: (self kept: 7)).
	memory splObj: SelectorDoesNotUnderstand put: dnuSym.
	specialSelectors := self newOldSpaceObjectWithSlots: Smalltalk specialSelectors size.
	memory fillObj: specialSelectors numSlots: Smalltalk specialSelectors size with: (memory integerObjectOf: 0).
	memory splObj: SpecialSelectors put: specialSelectors
]

{ #category : 'running' }
VMPinnedSymbolCogitTest >> setUpCogMethodEntry [
	cogit methodLabel address: cogit methodZone freeStart.
	super setUpCogMethodEntry
]

{ #category : 'tests' }
VMPinnedSymbolCogitTest >> testPinByteSymbolUpdatesCogMethodSelectorAndUnlinksMonomorphicSend [
	| oldSym newSym callerCogMethod calleeCogMethod receiverClass sendSite |
	oldSym := self newYoungByteSymbol.
	callerCogMethod := self jitMethod: (self findMethod: #methodWithSend:) selector: memory falseObject.
	memory storePointer: 1 ofObject: callerCogMethod methodObject withValue: oldSym.
	calleeCogMethod := self jitMethod: (self findMethod: #methodReturningNil) selector: oldSym.
	receiverClass := self newClassWithSlots: 1.

	sendSite := self
		linkSendIn: callerCogMethod
		to: calleeCogMethod
		receiver: (self newInstanceOf: receiverClass slots: 1).
	self assert: (cogit backEnd callTargetFromReturnAddress: sendSite) equals: calleeCogMethod asInteger + cogit entryOffset.

	newSym := memory pinObject: oldSym.
	self assert: (memory isForwarded: oldSym).
	self assert: newSym equals: (memory followForwarded: oldSym).
	self assert: calleeCogMethod selector equals: newSym.

	cogit unlinkSendsOf: newSym isMNUSelector: false.
	self assert: (cogit backEnd callTargetFromReturnAddress: sendSite) equals: sendTrampolineAddress
]

{ #category : 'tests' }
VMPinnedSymbolCogitTest >> testBecomeForwardByteSymbolUpdatesClosedPICSelectorAndFreesPICOnUnlink [
	| oldSym newSym array1 array2 callerCogMethod calleeCogMethod calleeCogMethod2 class1 class2 sendSite pic |
	oldSym := self
		newOldSpaceObjectWithSlots: 1
		format: memory firstByteFormat
		classIndex: (memory rawHashBitsOf: (self kept: 7)).
	newSym := self
		newOldSpaceObjectWithSlots: 1
		format: memory firstByteFormat
		classIndex: (memory rawHashBitsOf: (self kept: 7)).
	callerCogMethod := self jitMethod: (self findMethod: #methodWithSend:) selector: memory falseObject.
	memory storePointer: 1 ofObject: callerCogMethod methodObject withValue: oldSym.
	calleeCogMethod := self jitMethod: (self findMethod: #methodReturningNil) selector: oldSym.
	calleeCogMethod2 := self jitMethod: (self findMethod: #methodToCompile1) selector: oldSym.
	class1 := self newClassWithSlots: 1.
	class2 := self newClassWithSlots: 2.

	sendSite := self
		linkSendIn: callerCogMethod
		to: calleeCogMethod
		receiver: (self newInstanceOf: class1 slots: 1).
	pic := cogit
		cogPICSelector: oldSym
		numArgs: 0
		Case0Method: calleeCogMethod
		Case1Method: calleeCogMethod2 methodObject
		tag: (memory rawHashBitsOf: class2)
		isMNUCase: false.
	self assert: pic asInteger > cogit minCogMethodAddress.
	cogit backEnd rewriteCallAt: sendSite target: pic asInteger + cogit entryOffset.

	array1 := self newOldSpaceObjectWithSlots: 1 format: memory arrayFormat classIndex: ClassArrayCompactIndex.
	array2 := self newOldSpaceObjectWithSlots: 1 format: memory arrayFormat classIndex: ClassArrayCompactIndex.
	memory storePointer: 0 ofObject: array1 withValue: oldSym.
	memory storePointer: 0 ofObject: array2 withValue: newSym.
	self assert: (memory become: array1 with: array2 twoWay: false copyHash: true) equals: PrimNoErr.

	self assert: (memory isForwarded: oldSym).
	self assert: (memory followForwarded: oldSym) equals: newSym.
	self assert: pic selector equals: newSym.
	self assert: calleeCogMethod selector equals: newSym.

	cogit unlinkSendsOf: newSym isMNUSelector: false.
	self assert: pic cmType equals: CMFree.
	self assert: (cogit backEnd callTargetFromReturnAddress: sendSite) equals: sendTrampolineAddress
]
