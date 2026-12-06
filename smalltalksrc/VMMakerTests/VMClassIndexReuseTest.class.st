"
I check that machine code never runs the methods of a class freed by a full GC for the instances of the class that gets its class-table index next.

Send sites and closed-PIC cases use class indices as their tags.  A full GC expunges a class that has no instances (SpurMemoryManager>>#expungeDuplicateAndUnmarkedClasses:) and the next class entered into the table gets its index.  Before StackInterpreter>>#forgetFreedClassIndices, a send site linked for the freed class, or a PIC case with its index, kept that tag and dispatched the new class's instances to the freed class's machine code: wrong answers, and inst-var reads and writes outside the receiver when the layouts differ.
"
Class {
	#name : 'VMClassIndexReuseTest',
	#superclass : 'VMPrimitiveCallAbstractTest',
	#instVars : [
		'roots'
	],
	#category : 'VMMakerTests-JitTests',
	#package : 'VMMakerTests',
	#tag : 'JitTests'
}

{ #category : 'running' }
VMClassIndexReuseTest >> generateCaptureCStackPointers [
	"The tests read and patch machine code but never run it"

	^ false
]

{ #category : 'running' }
VMClassIndexReuseTest >> initializationOptions [

	^ super initializationOptions , { #ProcessorClass . DummyProcessor. #CloneOnGC. false. #CloneOnScavenge. false }
]

{ #category : 'running' }
VMClassIndexReuseTest >> jitOptions [

	"The jit options initialize VMClass again: keep the GC from cloning the simulation, which needs a processor that can run code"

	^ super jitOptions
		  at: #ProcessorClass put: DummyProcessor;
		  at: #CloneOnGC put: false;
		  at: #CloneOnScavenge put: false;
		  yourself
]

{ #category : 'helpers' }
VMClassIndexReuseTest >> jitMethod: aHostCompiledMethod selector: aSelectorOop [
	"The method builder gives the symbols it copies from the host method the host's class hash
	 as their class index, which a full GC cannot enumerate: give them the class kept at 7"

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
VMClassIndexReuseTest >> keep: anOop at: anIndex [
	"Keep anOop alive across full GCs, in the roots array held by an interpreter variable"

	memory storePointer: anIndex ofObject: roots withValue: anOop
]

{ #category : 'helpers' }
VMClassIndexReuseTest >> kept: anIndex [
	"Answer the object kept at anIndex; a full GC may have moved it"

	^ memory fetchPointer: anIndex ofObject: (self keptObjectInVMVariable2)
]

{ #category : 'helpers' }
VMClassIndexReuseTest >> linkSendIn: callerCogMethod to: calleeCogMethod receiver: receiver [
	"Link the send of #send in callerCogMethod to calleeCogMethod for the class of receiver,
	 as a send miss does, and answer the send site's return address"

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
VMClassIndexReuseTest >> newClassWithSlots: numSlots [
	"A class whose instances have numSlots fixed pointer fields, entered into the class table"

	| class |
	class := self newClassInOldSpaceWithSlots: numSlots instSpec: memory nonIndexablePointerFormat.
	memory ensureBehaviorHash: class.
	^ class
]

{ #category : 'helpers' }
VMClassIndexReuseTest >> newInstanceOf: aClass slots: numSlots [

	^ self
		  newObjectWithSlots: numSlots
		  format: memory nonIndexablePointerFormat
		  classIndex: (memory rawHashBitsOf: aClass)
]

{ #category : 'helpers' }
VMClassIndexReuseTest >> selectorSentBy: callerCogMethod [
	"The selector of the only send of the caller (#send in methodWithSend:), its first literal:
	 the callees and the PICs of that send must have it, as in the VM"

	^ memory fetchPointer: 1 ofObject: callerCogMethod methodObject
]

{ #category : 'running' }
VMClassIndexReuseTest >> setUp [

	| specialSelectors |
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
	"Unlinking a send looks its selector up in the special selectors first: none of them is #send"
	specialSelectors := self newOldSpaceObjectWithSlots: Smalltalk specialSelectors size.
	memory fillObj: specialSelectors numSlots: Smalltalk specialSelectors size with: (memory integerObjectOf: 0).
	memory splObj: SpecialSelectors put: specialSelectors
]

{ #category : 'running' }
VMClassIndexReuseTest >> setUpCogMethodEntry [
	"Without a processor that runs code, the C stack pointers are not captured; the ISAs with
	 out-of-line literals then ask whether a literal is in the current compilation, which needs
	 the method label's address, before the enilopmarts are generated"

	cogit methodLabel address: cogit methodZone freeStart.
	super setUpCogMethodEntry
]

{ #category : 'tests' }
VMClassIndexReuseTest >> testClosedPICCaseOfAClassFreedByAFullGCIsNotRunForTheClassThatGetsItsIndex [
	"A two-case closed PIC: case 0 (in the send site) for a live class, case 1 for a class
	 of 8 slots that a full GC frees; a class of no slot then gets its index"

	| selector callerCogMethod calleeCogMethod calleeCogMethod2 liveClass freedClass freedIndex sendSite pic newClass |
	callerCogMethod := self jitMethod: (self findMethod: #methodWithSend:) selector: memory falseObject.
	selector := self selectorSentBy: callerCogMethod.
	calleeCogMethod := self jitMethod: (self findMethod: #methodReturningNil) selector: selector.
	calleeCogMethod2 := self jitMethod: (self findMethod: #methodToCompile1) selector: selector.
	{ callerCogMethod. calleeCogMethod. calleeCogMethod2 } withIndexDo: [ :each :i |
		each cmUsageCount: 4.
		self keep: each methodObject at: i - 1 ].
	liveClass := self newClassWithSlots: 1.
	self keep: liveClass at: 3.
	freedClass := self newClassWithSlots: 8.
	freedIndex := memory rawHashBitsOf: freedClass.

	sendSite := self
		linkSendIn: callerCogMethod
		to: calleeCogMethod
		receiver: (self newInstanceOf: liveClass slots: 1).
	pic := cogit
		cogPICSelector: selector
		numArgs: 0
		Case0Method: calleeCogMethod
		Case1Method: calleeCogMethod2 methodObject
		tag: freedIndex
		isMNUCase: false.
	pic cmUsageCount: 4.
	cogit backEnd rewriteCallAt: sendSite target: pic asInteger + cogit entryOffset.

	freedClass := nil.
	memory fullGC.
	self assert: (memory classOrNilAtIndex: freedIndex) equals: memory nilObject.

	newClass := self newClassWithSlots: 0.
	self assert: (memory rawHashBitsOf: newClass) equals: freedIndex.

	"The PIC is freed and the send site that called it unlinked: a send to an instance
	 of the new class misses, instead of running case 1's method"
	self assert: pic cmType equals: CMFree.
	self assert: (cogit backEnd callTargetFromReturnAddress: sendSite) equals: sendTrampolineAddress
]

{ #category : 'tests' }
VMClassIndexReuseTest >> testClosedPICCaseOfAForwardedClassWithAHighIndexIsFreed [
	"After a class is becommed its class-table entry is forwarded until the table is scanned.
	 unlinkSendsLinkedForInvalidClasses frees every closed PIC with a case for such a class,
	 also when its index is beyond the number of class-table pages (4096 on 64 bits)"

	| selector callerCogMethod calleeCogMethod calleeCogMethod2 liveClass becommedClass otherClass becommedIndex sendSite pic |
	callerCogMethod := self jitMethod: (self findMethod: #methodWithSend:) selector: memory falseObject.
	selector := self selectorSentBy: callerCogMethod.
	calleeCogMethod := self jitMethod: (self findMethod: #methodReturningNil) selector: selector.
	calleeCogMethod2 := self jitMethod: (self findMethod: #methodToCompile1) selector: selector.
	liveClass := self newClassWithSlots: 1.
	memory classTableIndex: 5000.
	becommedClass := self newClassWithSlots: 8.
	becommedIndex := memory rawHashBitsOf: becommedClass.
	self assert: becommedIndex >= memory classTableRootSlots.
	otherClass := self newClassWithSlots: 8.

	sendSite := self
		linkSendIn: callerCogMethod
		to: calleeCogMethod
		receiver: (self newInstanceOf: liveClass slots: 1).
	pic := cogit
		cogPICSelector: selector
		numArgs: 0
		Case0Method: calleeCogMethod
		Case1Method: calleeCogMethod2 methodObject
		tag: becommedIndex
		isMNUCase: false.
	cogit backEnd rewriteCallAt: sendSite target: pic asInteger + cogit entryOffset.

	memory forward: becommedClass to: otherClass.
	cogit unlinkSendsLinkedForInvalidClasses.

	self assert: pic cmType equals: CMFree.
	self assert: (cogit backEnd callTargetFromReturnAddress: sendSite) equals: sendTrampolineAddress
]

{ #category : 'tests' }
VMClassIndexReuseTest >> testMonomorphicSendToAClassFreedByAFullGCIsNotRunForTheClassThatGetsItsIndex [
	"A send site linked for a class of 8 slots that a full GC frees; a class of no slot then gets its index"

	| selector callerCogMethod calleeCogMethod freedClass freedIndex sendSite newClass |
	callerCogMethod := self jitMethod: (self findMethod: #methodWithSend:) selector: memory falseObject.
	selector := self selectorSentBy: callerCogMethod.
	calleeCogMethod := self jitMethod: (self findMethod: #methodReturningNil) selector: selector.
	{ callerCogMethod. calleeCogMethod } withIndexDo: [ :each :i |
		each cmUsageCount: 4.
		self keep: each methodObject at: i - 1 ].
	freedClass := self newClassWithSlots: 8.
	freedIndex := memory rawHashBitsOf: freedClass.

	sendSite := self
		linkSendIn: callerCogMethod
		to: calleeCogMethod
		receiver: (self newInstanceOf: freedClass slots: 8).
	self assert: (cogit backEnd inlineCacheTagAt: sendSite) equals: freedIndex.

	freedClass := nil.
	memory fullGC.
	self assert: (memory classOrNilAtIndex: freedIndex) equals: memory nilObject.

	newClass := self newClassWithSlots: 0.
	self assert: (memory rawHashBitsOf: newClass) equals: freedIndex.

	"The send site is unlinked: a send to an instance of the new class misses, instead
	 of matching the freed class's tag and running its method"
	self assert: (cogit backEnd callTargetFromReturnAddress: sendSite) equals: sendTrampolineAddress
]

{ #category : 'tests' }
VMClassIndexReuseTest >> testSendsAndClosedPICsOfLiveClassesStayLinkedAfterAFullGCThatFreesAClass [
	"Only the tags of freed classes are dropped"

	| selector callerCogMethod calleeCogMethod calleeCogMethod2 liveClass liveClass2 freedClass sendSite pic |
	callerCogMethod := self jitMethod: (self findMethod: #methodWithSend:) selector: memory falseObject.
	selector := self selectorSentBy: callerCogMethod.
	calleeCogMethod := self jitMethod: (self findMethod: #methodReturningNil) selector: selector.
	calleeCogMethod2 := self jitMethod: (self findMethod: #methodToCompile1) selector: selector.
	{ callerCogMethod. calleeCogMethod. calleeCogMethod2 } withIndexDo: [ :each :i |
		each cmUsageCount: 4.
		self keep: each methodObject at: i - 1 ].
	liveClass := self newClassWithSlots: 1.
	self keep: liveClass at: 3.
	liveClass2 := self newClassWithSlots: 2.
	self keep: liveClass2 at: 4.
	freedClass := self newClassWithSlots: 8.

	sendSite := self
		linkSendIn: callerCogMethod
		to: calleeCogMethod
		receiver: (self newInstanceOf: liveClass slots: 1).
	pic := cogit
		cogPICSelector: selector
		numArgs: 0
		Case0Method: calleeCogMethod
		Case1Method: calleeCogMethod2 methodObject
		tag: (memory rawHashBitsOf: liveClass2)
		isMNUCase: false.
	pic cmUsageCount: 4.
	cogit backEnd rewriteCallAt: sendSite target: pic asInteger + cogit entryOffset.

	freedClass := nil.
	memory fullGC.

	self assert: pic cmType equals: CMPolymorphicIC.
	self
		assert: (cogit backEnd callTargetFromReturnAddress: sendSite)
		equals: pic asInteger + cogit entryOffset.
	self
		assert: (cogit backEnd inlineCacheTagAt: sendSite)
		equals: (memory rawHashBitsOf: (self kept: 3))
]

{ #category : 'tests' }
VMClassIndexReuseTest >> testInstructionCacheIsFlushedAfterAFullGCUnlinksASendAndFreesTheClosedPICItCalls [
	"A send site linked for a class that a full GC frees, rewritten to call a two-case closed PIC
	 whose case 1 is for another class that the same GC frees: unlinkSendsLinkedForInvalidClasses
	 unlinks the send (machine code written) and frees the PIC, and unlinkSendsToFree then finds
	 no send to the freed PIC left.  The instruction cache is flushed all the same (it was not:
	 unlinkSendsToFree cleared codeModified; nothing to see on x86_64, stale instructions on
	 ARM64, RISC-V and ARMv5)."

	| selector callerCogMethod calleeCogMethod calleeCogMethod2 freedClass freedClass2 sendSite pic flushes |
	callerCogMethod := self jitMethod: (self findMethod: #methodWithSend:) selector: memory falseObject.
	selector := self selectorSentBy: callerCogMethod.
	calleeCogMethod := self jitMethod: (self findMethod: #methodReturningNil) selector: selector.
	calleeCogMethod2 := self jitMethod: (self findMethod: #methodToCompile1) selector: selector.
	{ callerCogMethod. calleeCogMethod. calleeCogMethod2 } withIndexDo: [ :each :i |
		each cmUsageCount: 4.
		self keep: each methodObject at: i - 1 ].
	freedClass := self newClassWithSlots: 8.
	freedClass2 := self newClassWithSlots: 8.

	sendSite := self
		linkSendIn: callerCogMethod
		to: calleeCogMethod
		receiver: (self newInstanceOf: freedClass slots: 8).
	pic := cogit
		cogPICSelector: selector
		numArgs: 0
		Case0Method: calleeCogMethod
		Case1Method: calleeCogMethod2 methodObject
		tag: (memory rawHashBitsOf: freedClass2)
		isMNUCase: false.
	pic cmUsageCount: 4.
	cogit backEnd rewriteCallAt: sendSite target: pic asInteger + cogit entryOffset.

	freedClass := freedClass2 := nil.
	flushes := cogit processor iCacheFlushes.
	memory fullGC.

	self assert: pic cmType equals: CMFree.
	self assert: (cogit backEnd callTargetFromReturnAddress: sendSite) equals: sendTrampolineAddress.
	self assert: cogit processor iCacheFlushes > flushes
]

{ #category : 'tests' }
VMClassIndexReuseTest >> testInstructionCacheIsFlushedAfterUnlinkSendsToFreesAClosedPIC [
	"unlinkSendsTo:andFreeIf: of a method that is case 1 of a closed PIC frees the PIC, and
	 unlinkSendsToFree unlinks the send site that calls the PIC: the instruction cache is flushed
	 (it was not when a PIC was freed)."

	| selector callerCogMethod calleeCogMethod calleeCogMethod2 liveClass liveClass2 sendSite pic flushes |
	callerCogMethod := self jitMethod: (self findMethod: #methodWithSend:) selector: memory falseObject.
	selector := self selectorSentBy: callerCogMethod.
	calleeCogMethod := self jitMethod: (self findMethod: #methodReturningNil) selector: selector.
	calleeCogMethod2 := self jitMethod: (self findMethod: #methodToCompile1) selector: selector.
	{ callerCogMethod. calleeCogMethod. calleeCogMethod2 } withIndexDo: [ :each :i |
		each cmUsageCount: 4.
		self keep: each methodObject at: i - 1 ].
	liveClass := self newClassWithSlots: 1.
	self keep: liveClass at: 3.
	liveClass2 := self newClassWithSlots: 2.
	self keep: liveClass2 at: 4.

	sendSite := self
		linkSendIn: callerCogMethod
		to: calleeCogMethod
		receiver: (self newInstanceOf: liveClass slots: 1).
	pic := cogit
		cogPICSelector: selector
		numArgs: 0
		Case0Method: calleeCogMethod
		Case1Method: calleeCogMethod2 methodObject
		tag: (memory rawHashBitsOf: liveClass2)
		isMNUCase: false.
	pic cmUsageCount: 4.
	cogit backEnd rewriteCallAt: sendSite target: pic asInteger + cogit entryOffset.

	flushes := cogit processor iCacheFlushes.
	cogit unlinkSendsTo: calleeCogMethod2 methodObject andFreeIf: false.

	self assert: pic cmType equals: CMFree.
	self assert: (cogit backEnd callTargetFromReturnAddress: sendSite) equals: sendTrampolineAddress.
	self assert: cogit processor iCacheFlushes > flushes
]

{ #category : 'tests' }
VMClassIndexReuseTest >> testScanAfterABecomeDropsAForwardedUnhashedEntryWithoutAnotherFlush [
	"After a become of a class, the class-table scan drops the entry when the class it now
	 forwards to has no hash.  postBecomeAction: ran first and already forgot the entry in the
	 caches (it was forwarded then), so the next full GC need not flush them again."

	| becommedClass index unhashedClass |
	becommedClass := self newClassWithSlots: 8.
	index := memory rawHashBitsOf: becommedClass.
	unhashedClass := self newClassInOldSpaceWithSlots: 8 instSpec: memory nonIndexablePointerFormat.
	self assert: (memory rawHashBitsOf: unhashedClass) equals: 0.
	memory forward: becommedClass to: unhashedClass.
	memory classIndicesFreed: false.

	memory postBecomeScanClassTable: (SpurMemoryManager bindingOf: #BecameActiveClassFlag) value.

	self assert: (memory classOrNilAtIndex: index) equals: memory nilObject.
	self deny: memory classIndicesFreed
]

{ #category : 'tests' }
VMClassIndexReuseTest >> testScanThatDropsAnUnhashedEntryThatWasNotForwardedFreesItsIndex [
	"An unhashed class in the class table that was not forwarded (no postBecomeAction: saw it as
	 invalid): the scan drops it and notes the freed index for forgetFreedClassIndices"

	| index unhashedClass |
	index := memory rawHashBitsOf: (self newClassWithSlots: 8).
	unhashedClass := self newClassInOldSpaceWithSlots: 8 instSpec: memory nonIndexablePointerFormat.
	"classAtIndex:put: refuses an unhashed class: store it in the table's page directly"
	memory
		storePointerUnchecked: (index bitAnd: memory classTableMinorIndexMask)
		ofObject: (memory fetchPointer: index >> memory classTableMajorIndexShift ofObject: memory hiddenRootsObject)
		withValue: unhashedClass.
	self assert: (memory classOrNilAtIndex: index) equals: unhashedClass.
	memory classIndicesFreed: false.

	memory postBecomeScanClassTable: (SpurMemoryManager bindingOf: #BecameActiveClassFlag) value.

	self assert: (memory classOrNilAtIndex: index) equals: memory nilObject.
	self assert: memory classIndicesFreed
]
