Class {
	#name : 'VMSpurOldSpaceGarbageCollectorTest',
	#superclass : 'VMSpurInitializedOldSpaceTest',
	#instVars : [
		'objectStackLimit'
	],
	#category : 'VMMakerTests-MemoryTests',
	#package : 'VMMakerTests',
	#tag : 'MemoryTests'
}

{ #category : 'assertion' }
VMSpurOldSpaceGarbageCollectorTest >> assertHashOf: anOop equals: aHash [ 
	self assert: (memory hashBitsOf: anOop) equals: aHash
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> deltaFreeSpaceAfterGC: aBlock [ 
	| initialSpace lastObjectToBeRemembered sizeOfLastObject |
	"The planning compactor frees object by sliding, and therefore does not reclaim memory if there is only dead objects in the oldspace."
	"The free objects are only reclaimed when there is a object after it."
	"We allocate objects during the setup"
	memory fullGC. 
	
	initialSpace := memory totalFreeListBytes.
	
	aBlock value.
	
	lastObjectToBeRemembered := self newOldSpaceObjectWithSlots: 0.
	self keepObjectInVMVariable1: lastObjectToBeRemembered.
	sizeOfLastObject := memory bytesInObject: lastObjectToBeRemembered.
	
	memory fullGC.
	
	^ initialSpace - sizeOfLastObject - memory totalFreeListBytes
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> initializationOptions [

	^ super initializationOptions , { 
		#ObjStackPageSlots . objectStackLimit }
]

{ #category : 'testing' }
VMSpurOldSpaceGarbageCollectorTest >> isValidFirstBridge [

	^ memory segmentManager
		isValidSegmentBridge: (memory segmentManager bridgeAt: 0)
]

{ #category : 'running' }
VMSpurOldSpaceGarbageCollectorTest >> runCaseManaged [ 

	^ self runCase
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> setUp [

	objectStackLimit :=  10.
	super setUp.
	"[HACK]
	 When the GC checks for stack integrity we should have *something* resembling a stack.
	 For now adding a dummy frame works well enough :)"
	stackBuilder addNewFrame; buildStack.
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAllocateObjectBiggerThanSizeOfFreeSpace [

	| anObjectOop slotsNumber |
	slotsNumber := memory totalFreeOldSpace / memory wordSize.
	
	anObjectOop := self newObjectWithSlots: slotsNumber.

	self assert: anObjectOop isNil
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAllocateObjectBiggerThanSizeOfFreeSpaceShouldPlanifyGC [

	| anObjectOop slotsNumber |
	slotsNumber := memory totalFreeOldSpace / memory wordSize.
	
	anObjectOop := self newObjectWithSlots: slotsNumber.

	self assert: memory needGCFlag
]

{ #category : 'testCompactor' }
VMSpurOldSpaceGarbageCollectorTest >> testAllocateObjectRightBeforeOverflowingFreeChunk [
	| chuckSize chunk next object free |

	"before GC:
		dead object
		free chunk with overflow header
	after GC:
		free chunk
		free chunk with overflow header
	
	Note: this scenario expects the free chunks to not be coallesced.
	Improve this test if the memory manager become more efficient."

	memory fullGC.

	"Allocate a contiguous chunk of memory to be splited into entities"
	chuckSize := 512*8.
	chunk := next := memory allocateOldSpaceChunkOfBytes: chuckSize.
	"first entity is an object to be free"
	object := next := memory initializeHeaderOfStartAddress: next numSlots: 5 format: memory arrayFormat classIndex: memory arrayClassIndexPun pinned: false.	
	next := memory objectAfter: next.
	"second entity is a free chunk with an overflow header"
	free := next := memory freeChunkWithBytes: chunk + chuckSize - next at: next.
	next := memory objectAfter: next.
	
	self assert: (memory isFreeObject: object) not.
	self assert: (memory isFreeObject: free).
		
	memory fullGC.

	self assert: (memory isFreeObject: object).
	self assert: (memory isFreeObject: free).
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAllocateObjectWithFreeSpaceSize [

	| anObjectOop slotsNumber |
	slotsNumber := memory totalFreeOldSpace - (self objectHeaderSize * 2) / memory wordSize.
	
	anObjectOop := self newOldSpaceObjectWithSlots: slotsNumber. "Big object have 2 wordSize of header"

	self assert: anObjectOop isNotNil
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAllocateObjectWithFreeSpaceSizeShouldBeZero [

	| anObjectOop slotsNumber |
	slotsNumber := memory totalFreeOldSpace - (self objectHeaderSize * 2) / memory wordSize.
	
	anObjectOop := self newObjectWithSlots: slotsNumber. "Big object have 2 wordSize of header"
	
	self assert: memory totalFreeOldSpace equals: 0
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAllocateObjectWithFreeSpaceSizeShouldPlanifyGC [

	| anObjectOop slotsNumber |
	slotsNumber := memory totalFreeOldSpace / memory wordSize.
	
	anObjectOop := self newObjectWithSlots: slotsNumber - 2. "Big object have 2 wordSize of header"
	
	self assert: memory needGCFlag
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAnOldObjectNotReferencedShouldBeCollected [

	| deltaFreeSpace |
	deltaFreeSpace := self deltaFreeSpaceAfterGC: [ 
		              self newOldSpaceObjectWithSlots: 0 ].

	self assert: deltaFreeSpace equals: 0
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAnOldObjectReferencedFromNewObjectShouldBeCollected [

	| deltaFreeSpace |
	deltaFreeSpace := self deltaFreeSpaceAfterGC: [ 
		              | oldObj newObj |
		              oldObj := self newOldSpaceObjectWithSlots: 0.
		              newObj := self newObjectWithSlots: 1.
		              memory storePointer: 0 ofObject: newObj withValue: oldObj ].

	self assert: deltaFreeSpace equals: 0
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAnOldObjectReferencedFromRememberedPermObjectShouldBeKept [

	| oldObjectSize deltaFreeSpace |
	deltaFreeSpace := self deltaFreeSpaceAfterGC: [ | permOop oldOop |
		                  permOop := self newPermanentObjectWithSlots: 1.
		                  oldOop := self newOldSpaceObjectWithSlots: 0.
		                  oldObjectSize := memory bytesInObject: oldOop.
		                  memory storePointer: 0 ofObject: permOop withValue: oldOop ].

	self assert: deltaFreeSpace equals: oldObjectSize
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAnOldObjectReferencedFromUnreferencedCycleObjectShouldBeCollected [

	| deltaFreeSpace |
	deltaFreeSpace := self deltaFreeSpaceAfterGC: [ 
		              | obj1 obj2 |
		              obj1 := self newOldSpaceObjectWithSlots: 1.
		              obj2 := self newOldSpaceObjectWithSlots: 1.
		              memory storePointer: 0 ofObject: obj1 withValue: obj2.
		              memory storePointer: 0 ofObject: obj2 withValue: obj1 ].

	self assert: deltaFreeSpace equals: 0
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAnOldObjectReferencedFromVMVariableShouldBeKept [

	| oldOop objectSize deltaFreeSpace |
	deltaFreeSpace := self deltaFreeSpaceAfterGC: [ 
		                  oldOop := self newOldSpaceObjectWithSlots: 0.
		                  objectSize := memory bytesInObject: oldOop.
		                  self keepObjectInVMVariable2: oldOop ].


	self deny: (memory isFreeObject: oldOop).
	self assert: deltaFreeSpace equals: objectSize
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testAnOldObjectReferencedFromVMVariableShouldBeMoved [

	| anObjectOop hash |
	1 timesRepeat: [ self newOldSpaceObjectWithSlots: 0 ].
	
	anObjectOop := self newOldSpaceObjectWithSlots: 0.

	self keepObjectInVMVariable1: anObjectOop.
	hash := memory hashBitsOf: anObjectOop.
		
	memory fullGC.
	"after this point anObjectOop cannot be used anymore as it has been moved by the compacting phase.
	We have to use the hash instead."
	
	self deny: anObjectOop equals: self keptObjectInVMVariable1.
	self assertHashOf: self keptObjectInVMVariable1 equals: hash
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testArrayOfPermanentObjectsPointingToOldObjectsIsCorrectlyMantained [

	| deltaFreeSpace arrayOfPerms objectsSize aPermObject anOldObject originalRememberedSetSize afteRememberedSetSize numberOfObjects originalNewRememberedSetSize afteNewRememberedSetSize |

	originalRememberedSetSize := memory bytesInObject: memory getFromPermToOldSpaceRememberedSet objectOop. 
	originalNewRememberedSetSize := memory bytesInObject: memory getFromPermToNewSpaceRememberedSet objectOop. 

	numberOfObjects := 4096.

	deltaFreeSpace := self deltaFreeSpaceAfterGC: [ 
								arrayOfPerms := self newOldSpaceArrayWithSlots: numberOfObjects.
								objectsSize := memory bytesInObject: arrayOfPerms.
								0 to: numberOfObjects - 1 do: [ :i |
									anOldObject := self newOldSpaceObjectWithSlots: 0.
									aPermObject := self newPermanentObjectWithSlots: 1.
									objectsSize := objectsSize + (memory bytesInObject: anOldObject).
									memory storePointer: 0 ofObject: aPermObject withValue: anOldObject.
									memory storePointer: i ofObject: arrayOfPerms withValue: aPermObject ].
		                  self keepObjectInVMVariable2: arrayOfPerms ].

	afteRememberedSetSize := memory bytesInObject: memory getFromPermToOldSpaceRememberedSet objectOop.
	afteNewRememberedSetSize := memory bytesInObject: memory getFromPermToNewSpaceRememberedSet objectOop.

	self assert: deltaFreeSpace equals: objectsSize + (afteRememberedSetSize - originalRememberedSetSize) + (afteNewRememberedSetSize - originalNewRememberedSetSize)
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testArrayOfPermanentObjectsPointingToOldObjectsIsCorrectlyMantainedWhenObjectsMoved [

	| numberOfObjects originalHashes permArray anOldObject |
	numberOfObjects := 4096.
	originalHashes := Array new: numberOfObjects.

	self deltaFreeSpaceAfterGC: [ 
		permArray := self newPermanentObjectWithSlots: numberOfObjects.

		"Objects to be collected"
		self newOldSpaceObjectWithSlots: 0.
		self newOldSpaceObjectWithSlots: 0.

		1 to: numberOfObjects do: [ :i |
			anOldObject := self newOldSpaceObjectWithSlots: 0.
			originalHashes at: i put: (memory hashBitsOf: anOldObject). 
			memory storePointer: (i - 1) ofObject: permArray withValue: anOldObject ]].

	1 to: numberOfObjects do: [ :i |
		self assert: (originalHashes at: i) equals: (memory hashBitsOf: (memory fetchPointer: i - 1 ofObject: permArray))]
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testChainOfFirableEphemerons [

	"This test creates a set of ephemerons on the old space that should be fired because their key is not referenced.
	However, the only strong reference to an ephemeron is in another ephemeron.
	Since all ephemerons depend on different keys, all should be fired at the same time."

	| mourned previousEphemeron ephemerons |
	self createEphemeronClass.
	previousEphemeron := memory nilObject.
	ephemerons := 3.
	1 to: ephemerons do: [ :i | | ephemeronKey ephemeronObjectOop |
		ephemeronKey := self newZeroSizedObject.
		"An ephemeron with 3 slots"
		ephemeronObjectOop := self newOldEphemeronObject.
		memory
			storePointer: 0 "key"
			ofObject: ephemeronObjectOop
			withValue: ephemeronKey.
		memory
			storePointer: 1 "value"
			ofObject: ephemeronObjectOop
			withValue: previousEphemeron.
		previousEphemeron := ephemeronObjectOop.
	].
	
	"Force the first ephemeron in the chain to not be collected by putting it in an intepreter register"
	self keepObjectInVMVariable1: previousEphemeron.

	self assert: memory validObjStacks.
	memory unscannedEphemeronsQueueInitialSize: ephemerons.
	memory fullGC.

	mourned := 0.
	[ memory dequeueMourner notNil ] whileTrue: [ mourned := mourned + 1 ].
	self
		assert: mourned
		equals: ephemerons
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testChainOfFirableEphemeronsWithNonFirableHead [

	"This test creates a set of ephemerons on the old space that should be fired because their key is not referenced.
	The only strong reference to an ephemeron is in another ephemeron.
	
	However, the head of the list is an ephemeron with a referenced key!
	Since all other ephemerons depend on different keys, all should be fired at the same time."

	| mourned previousEphemeron nonFirableEphemeron |
	self createEphemeronClass.
	previousEphemeron := memory nilObject.
	1 to: 5 do: [ :i | | ephemeronKey ephemeronObjectOop |
		ephemeronKey := self newZeroSizedObject.
		ephemeronObjectOop := self newOldEphemeronObject.
		memory
			storePointer: 0 "key"
			ofObject: ephemeronObjectOop
			withValue: ephemeronKey.
		memory
			storePointer: 1 "value"
			ofObject: ephemeronObjectOop
			withValue: previousEphemeron.
		previousEphemeron := ephemeronObjectOop.
	].

	nonFirableEphemeron := self newOldEphemeronObject.
	memory
			storePointer: 0 "key"
			ofObject: nonFirableEphemeron
			withValue: memory nilObject.
		memory
			storePointer: 1 "value"
			ofObject: nonFirableEphemeron
			withValue: previousEphemeron.
	
	"Force the first ephemeron in the chain to not be collected by putting it in an intepreter register"
	self keepObjectInVMVariable1: nonFirableEphemeron.

	self assert: memory validObjStacks.
	memory unscannedEphemeronsQueueInitialSize: 5.
	memory fullGC.

	mourned := 0.
	[ memory dequeueMourner notNil ] whileTrue: [ mourned := mourned + 1 ].
	self
		assert: mourned
		equals: 5
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testChainOfFirableEphemeronsWithOldKeys [

	"This test creates a set of ephemerons on the old space that should be fired because their key is not referenced.
	However, the only strong reference to an ephemeron is in another ephemeron.
	Since all ephemerons depend on different keys, all should be fired at the same time."

	| mourned previousEphemeron ephemerons |
	self createEphemeronClass.
	previousEphemeron := memory nilObject.
	ephemerons := 3.
	1 to: ephemerons do: [ :i | | ephemeronKey ephemeronObjectOop |
		ephemeronKey := self newOldSpaceObjectWithSlots: 0.
		"An ephemeron with 3 slots"
		ephemeronObjectOop := self newOldEphemeronObject.
		memory
			storePointer: 0 "key"
			ofObject: ephemeronObjectOop
			withValue: ephemeronKey.
		memory
			storePointer: 1 "value"
			ofObject: ephemeronObjectOop
			withValue: previousEphemeron.
		previousEphemeron := ephemeronObjectOop.
	].
	
	"Force the first ephemeron in the chain to not be collected by putting it in an intepreter register"
	self keepObjectInVMVariable1: previousEphemeron.

	self assert: memory validObjStacks.
	memory unscannedEphemeronsQueueInitialSize: ephemerons.
	memory fullGC.

	mourned := 0.
	[ memory dequeueMourner notNil ] whileTrue: [ mourned := mourned + 1 ].
	self
		assert: mourned
		equals: ephemerons
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testCompactEphemeronQueuePass1 [

	| ephemeron |

	"Hole, then mourn queue"
	self newOldSpaceObjectWithSlots: 0.
	memory initializeMournQueue.

	"Hole, then ephemeron. Does not really need to be an ephemeron for this tests, any object does it"
	self newOldSpaceObjectWithSlots: 0.	
	ephemeron := self newOldSpaceObjectWithSlots: 0.
	self keepObjectInVMVariable1: ephemeron.
	memory push: ephemeron onObjStack: memory mournQueue.

	"Compact in one pass"
	memory garbageCollectForSnapshot.
	
	self assert: (memory sizeOfObjStack: memory mournQueue) equals: 1.
	self assert: memory dequeueMourner equals: self keptObjectInVMVariable1.
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testCompactEphemeronQueuePass2 [

	| ephemeron |

	"For first compaction pass"
	"Hole, then mourn queue"
	self newOldSpaceObjectWithSlots: 0.
	memory initializeMournQueue.

	"For second compaction pass"
	"Hole, then ephemeron. Does not really need to be an ephemeron for this tests, any object does it"
	self newOldSpaceObjectWithSlots: 0.	
	ephemeron := self newOldSpaceObjectWithSlots: 0.
	self keepObjectInVMVariable1: ephemeron.
	memory push: ephemeron onObjStack: memory mournQueue.

	"Set the number of objects to compact per compact Phase.
	We set N=1 to make two compaction phases.
	The first phase will compact the mourn queue.
	The second phase will compact the ephemeron."
	memory compactor savedFirstFieldSpaceMaxSlots: 1.
	
	"Compact"
	memory garbageCollectForSnapshot.
	
	self assert: (memory sizeOfObjStack: memory mournQueue) equals: 1.
	self assert: memory dequeueMourner equals: self keptObjectInVMVariable1.
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testDoNotCollectRoots [

	memory fullGC.
	
	self deny: (memory isFreeObject: (memory nilObject)).
	self deny: (memory isFreeObject: (memory trueObject)).
	self deny: (memory isFreeObject: (memory falseObject)).
	self deny: (memory isFreeObject: (memory freeListsObj)).
]

{ #category : 'tests-OldSpaceSize' }
VMSpurOldSpaceGarbageCollectorTest >> testDoubleForwardToYoungs [

		| obj1 obj2 obj3 arrFrom arrTo arrFrom2 arrTo2 |

		obj1 := self newObjectWithSlots: 1.
		obj2 := self newOldSpaceObjectWithSlots: 1.
		obj3 := self newOldSpaceObjectWithSlots: 1.

		arrFrom := self newArrayWithSlots: 1.
		arrTo := self newArrayWithSlots: 1.

		memory storePointer: 0 ofObject: arrFrom withValue: obj2.
		memory storePointer: 0 ofObject: arrTo withValue: obj1.
		memory become: arrFrom with: arrTo twoWay: false copyHash: false.
		"obj2 forwards to obj1, but since obj1 is newspace, obj2 is remembered"

		arrFrom2 := self newOldSpaceArrayWithSlots: 1.
		arrTo2 := self newOldSpaceArrayWithSlots: 1.
		memory storePointer: 0 ofObject: arrFrom2 withValue: obj3.
		memory storePointer: 0 ofObject: arrTo2 withValue: obj2.
		"Here, arrFrom2 & arrTo2 (oldspace) contains only oldspace."

		memory become: arrFrom2 with: arrTo2 twoWay: false copyHash: false.

		"We want arrFrom2 & arrTo2 points to obj1 and be remembered"
		self assert: (memory fetchPointer: 0 ofObject: arrFrom2) equals: obj1.
		self assert: (memory isRemembered: arrFrom2).
		self assert: (memory fetchPointer: 0 ofObject: arrTo2) equals: obj1.
		self assert: (memory isRemembered: arrTo2).
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testEphemeronDiscoverKey [

	| roots ephemeron1 ephemeron2 ephemeron3 key1 key2 key3 |

	"roots: E1 E2 K2
	 E1 key: K1
	 E2 Key: K2 value: K1.
	 E3 key: K3.
	
	We assume the the scaning order E1 E2 E3 K2.
	* E1 is marked but not scanned since K1 is not marked, E1 instead is put on unscannedEphemerons for future processing.
	* Same for E2 because K2 is not marked.
	* Same for E3 because K3 is not marked.
	* K2 is then marked.
	Then
	* E1 remains on unscannedEphemerons because K1 is still unmarked.
	* E2 is removed from unscannedEphemerons because K2 is marked. This triggers a scan on E2, that marks K1.
	* E3 remains on unscannedEphemerons because K3 is still unmarked.
	Then
	* E1 is removed from unscannedEphemerons because K1 is marked. This triggers a scan on E1, that does nothing here.
	* E3 remains on unscannedEphemerons because K3 is still unmarked.
	Then
	* E3 remains on unscannedEphemerons because K3 is still unmarked.
	Then
	* E3 is fired, removed from unscannedEphemerons, and scanned (that does nothing here).
	Then
	* unscannedEphemerons is empty, we leave
	"

	"Note: roots are stored in reverse order because slots are scanned from the last one to the first one"
	roots := self newOldSpaceArrayWithSlots: 4. "K2 E3 E2 E1"
	self keepObjectInVMVariable1: roots.

	ephemeron1 := self newOldEphemeronObjectWithSlots: 1. "K1"
	memory storePointer: 3 ofObject: roots withValue: ephemeron1.

	key1 := self newOldSpaceObjectWithSlots: 0.
	memory storePointer: 0 ofObject: ephemeron1 withValue: key1.

	ephemeron2 := self newOldEphemeronObjectWithSlots: 2. "K2 K1"
	memory storePointer: 2 ofObject: roots withValue: ephemeron2.

	key2 := self newOldSpaceObjectWithSlots: 0.
	memory storePointer: 0 ofObject: roots withValue: key2.
	memory storePointer: 0 ofObject: ephemeron2 withValue: key2.
	memory storePointer: 1 ofObject: ephemeron2 withValue: key1.

	ephemeron3 := self newOldEphemeronObjectWithSlots: 1. "K3"
	memory storePointer: 1 ofObject: roots withValue: ephemeron3.

	key3 := self newOldSpaceObjectWithSlots: 0.
	memory storePointer: 0 ofObject: ephemeron3 withValue: key3.
	
	memory setCheckForLeaks: 63 "all".
	memory fullGC.
	
	self assert: memory coInterpreter pendingFinalizationSignals equals: 1.
	self assert: memory dequeueMourner equals: ephemeron3.
	self assert: memory dequeueMourner equals: nil.

]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testEphemeronOverflowUnscannedEphemeronQueue [

	"This test Fires more ephemerons than those that fit in a single page of the mourn queue.
	All ephemerons should be put in the mourn queue.
	The mourn queue should grow with new pages to make them all fit.
	Then we test we can extract all the objects from the queue"	

	| ephemeronKey ephemeronContainer mourned numberJustOverLimit |
	self createEphemeronClass.
	ephemeronKey := self newZeroSizedObject.
	ephemeronContainer := self newObjectWithSlots: 10.
	numberJustOverLimit := 10.
	1 to: numberJustOverLimit do: [ :i | | ephemeronObjectOop |
		ephemeronObjectOop := self newEphemeronObject.
		memory
			storePointer: 0 "zero based"
			ofObject: ephemeronObjectOop
			withValue: ephemeronKey.
		memory
			storePointer: i - 1 "zero based"
			ofObject: ephemeronContainer
			withValue: ephemeronObjectOop
	 ].
	"Force object to not be collected by putting them in special variables"
	self keepObjectInVMVariable1: ephemeronContainer.

	self assert: memory validObjStacks.
	memory unscannedEphemeronsQueueInitialSize: numberJustOverLimit - 1.
	memory fullGC.

	mourned := 0.
	[ memory dequeueMourner notNil ] whileTrue: [ mourned := mourned + 1 ].
	self
		assert: mourned
		equals: numberJustOverLimit
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testEphemeronWithImmediateKeyShouldNotFail [

	| ephemeron1 key |
	ephemeron1 := self newEphemeronObjectWithSlots: 5.
	self keepObjectInVMVariable1: ephemeron1.
	key := memory integerObjectOf: 15.
	memory storePointer: 0 ofObject: ephemeron1 withValue: key.

	memory setCheckForLeaks: 63. "all"
	memory fullGC.

	self
		assert:
		(memory fetchInteger: 0 ofObject: self keptObjectInVMVariable1)
		equals: 15
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testEphemeronsWithSameKeyNewSpaceOldSpace [

	| ephemeronObjectOopOne ephemeronObjectOopTwo nonEphemeronObjectOop |
	"set up"
	memory initializeMournQueue.
	self createEphemeronClass.
	
	ephemeronObjectOopOne := self newEphemeronObject.
	ephemeronObjectOopTwo := self newEphemeronObject.
	nonEphemeronObjectOop := self newOldSpaceObjectWithSlots: 0.

	"Both ephemerons share the same key"
	memory storePointer: 0
		ofObject: ephemeronObjectOopOne
		withValue: nonEphemeronObjectOop.
	memory storePointer: 0
		ofObject: ephemeronObjectOopTwo
		withValue: nonEphemeronObjectOop.

	self keepObjectInVMVariable1: ephemeronObjectOopOne.
	self keepObjectInVMVariable2: ephemeronObjectOopTwo.

	"Collect non ephemeron object"
	memory fullGC.
	ephemeronObjectOopOne := memory remapObj: ephemeronObjectOopOne.
	ephemeronObjectOopTwo := memory remapObj: ephemeronObjectOopTwo.

	self assert: ({ ephemeronObjectOopOne. ephemeronObjectOopTwo } includes: memory dequeueMourner).
	self assert: ({ ephemeronObjectOopOne. ephemeronObjectOopTwo } includes: memory dequeueMourner)
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> fillOldSpaceWithLiveObjectsAndCollect [
	"Fill old space with objects that stay alive (from an array kept in a VM variable), then
	 run a global GC: the heap is then nearly all live, with little free space, and its size
	 is the one of the last global GC.  Answer the number of slots of an object that no free
	 chunk can hold."

	| root count filler |
	root := self newOldSpaceArrayWithSlots: 1024.
	self keepObjectInVMVariable1: root.
	count := 0.
	[ count < 1024 and: [
		(filler := self newOldSpaceObjectWithSlots: 1000) notNil ] ] whileTrue: [
			memory storePointer: count ofObject: root withValue: filler.
			count := count + 1 ].
	self assert: count < 1024. "old space is full"
	memory setHeapGrowthToSizeGCRatio: 0.333333. "the default of the VM (initializeObjectMemory:)"
	memory fullGC.
	^ memory totalFreeOldSpace // memory wordSize + 64
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> pushNewWithArgFrameFor: aClass size: numSlots [
	"The receiver and argument of primitiveNewWithArg, on the frame of setUp, which a global GC
	 can trace (the primitive may run one: SpurMemoryManager>>#makeRoomInOldSpaceFor:)"

	interpreter push: aClass.
	interpreter push: (memory integerObjectOf: numSlots)
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testGrowOldSpaceWithinGCRatio [
	"An object that no free chunk can hold makes old space grow while the heap stays within
	 heapGrowthToSizeGCRatio of its size at the last global GC"

	| numSlots bytes segments |
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	bytes := memory objectBytesForSlots: numSlots.
	self assert: (memory
			 allocateSlotsInOldSpace: numSlots
			 format: memory arrayFormat
			 classIndex: memory arrayClassIndexPun) isNil.
	self assert: bytes
		< (memory segmentManager totalOldSpaceCapacity - memory totalFreeOldSpace * memory getHeapGrowthToSizeGCRatio).
	segments := memory segmentManager numSegments.

	self assert: (memory growOldSpaceWithinGCRatioFor: bytes).

	self assert: memory segmentManager numSegments equals: segments + 1.
	self deny: (memory
			 allocateSlotsInOldSpace: numSlots
			 format: memory arrayFormat
			 classIndex: memory arrayClassIndexPun) isNil
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testGrowOldSpaceWithinGCRatioRefusesBeyondTheRatio [
	"With a ratio of 0, any growth is beyond it"

	| numSlots segments |
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	segments := memory segmentManager numSegments.

	self deny: (memory growOldSpaceWithinGCRatioFor: (memory objectBytesForSlots: numSlots)).

	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgBeyondTheGCRatioRunsAGlobalGCAndRetries [
	"Beyond the ratio, the primitive no longer fails into the image's global GC
	 (Behavior>>#handleFailingBasicNew: -> Smalltalk garbageCollect): it runs the VM's own global
	 GC, which here frees the room, and answers the object, without growing old space"

	| class numSlots segments fullGCs newObj |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	self keepObjectInVMVariable1: memory nilObject. "the fillers are garbage now"
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	self pushNewWithArgFrameFor: class size: numSlots.
	segments := memory segmentManager numSegments.
	fullGCs := memory statFullGCs.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	newObj := interpreter stackTop.
	self assert: (memory numSlotsOf: newObj) equals: numSlots.
	self assert: (memory fetchPointer: numSlots - 1 ofObject: newObj) equals: memory nilObject.
	self assert: memory statFullGCs equals: fullGCs + 1.
	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgBeyondTheGCRatioRunsAGlobalGCEvenBeforeTheFirstOne [
	"A VM that has not run any global GC yet (statFullGCs 0, as after start-up) runs one too,
	 instead of growing old space without limit (makeRoomInOldSpaceFor:, fullGCsAtFailedRoom)"

	| class numSlots segments |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	self keepObjectInVMVariable1: memory nilObject. "the fillers are garbage now"
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	memory statistics instVarNamed: 'statFullGCs' put: 0.
	self pushNewWithArgFrameFor: class size: numSlots.
	segments := memory segmentManager numSegments.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots.
	self assert: memory statFullGCs equals: 1.
	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgBeyondTheGCRatioGrowsOldSpaceAfterTheGlobalGC [
	"Beyond the ratio, with everything live: the VM's global GC frees no room, so the primitive
	 grows old space by at least the object, as the image's handleFailingBasicNew: does after its
	 GC (Smalltalk growMemoryByAtLeast:), and answers the object"

	| class numSlots segments fullGCs newObj |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	self pushNewWithArgFrameFor: class size: numSlots.
	segments := memory segmentManager numSegments.
	fullGCs := memory statFullGCs.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	newObj := interpreter stackTop.
	self assert: (memory numSlotsOf: newObj) equals: numSlots.
	self assert: (memory getMemoryMap isOldObject: newObj).
	self assert: memory statFullGCs equals: fullGCs + 1.
	self assert: memory segmentManager numSegments equals: segments + 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgFailsWhenOldSpaceCannotGrow [
	"Beyond the ratio, everything live, and old space at maxOldSpaceSize: old space cannot grow,
	 so the primitive fails at once, without a global GC of its own (the image's code runs one
	 right after, then signals OutOfMemory): one global GC in all before OutOfMemory, not two"

	| class numSlots segments fullGCs |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	memory setMaxOldSpaceSize: memory segmentManager totalBytesInSegments.
	self pushNewWithArgFrameFor: class size: numSlots.
	segments := memory segmentManager numSegments.
	fullGCs := memory statFullGCs.

	"(it checks maxOldSpaceSize before it grows: no error is logged, which in simulation would
	 signal one, VMClass>>#logError:withArgs:)"
	interpreter primitiveNewWithArg.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrNoMemory.
	self assert: memory statFullGCs equals: fullGCs.
	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> globalGCsOfPrimitiveNewWithArgWhenGlobalGCsSinceAFailedRoomAre: count [
	"Old space full of live objects, beyond the GC ratio, and the primitive's last global GC, for
	 an object of the same size, found no room and old space could not grow (failedRoomBytes and
	 fullGCsAtFailedRoom, as the OS refusing the memory leaves them), count global GCs ago: answer
	 how many global GCs primitiveNewWithArg runs for that object, which no free chunk holds (it
	 then grows old space and answers it)"

	| class numSlots fullGCs |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	fullGCs := memory statFullGCs.
	memory instVarNamed: 'failedRoomBytes' put: (memory
			 byteSizeOfInstanceOf: class
			 withIndexableSlots: numSlots
			 errInto: [ :code | self fail ]).
	memory instVarNamed: 'fullGCsAtFailedRoom' put: fullGCs - count.
	self pushNewWithArgFrameFor: class size: numSlots.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots.
	^ memory statFullGCs - fullGCs
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgRunsNoSecondGlobalGCWhileThereIsNoRoom [
	"The primitive's last global GC found no room and old space could not grow: the image's code
	 then runs its own GC and calls the primitive again (handleFailingFailingBasicNew:, also after
	 a handler resumed its OutOfMemory).  With no global GC since, the primitive runs none of its
	 own (here it grows old space instead)"

	self assert: (self globalGCsOfPrimitiveNewWithArgWhenGlobalGCsSinceAFailedRoomAre: 0) equals: 0
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgRunsNoGlobalGCAfterTheImagesOne [
	"One global GC since the primitive's failed one (the image's own, before it calls the primitive
	 again): the primitive runs none of its own, so that an allocation that cannot be satisfied
	 costs one global GC per OutOfMemory, as before"

	self assert: (self globalGCsOfPrimitiveNewWithArgWhenGlobalGCsSinceAFailedRoomAre: 1) equals: 0
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgRunsAGlobalGCAgainAfterTwo [
	"Two global GCs since the primitive's failed one: it runs one of its own again"

	self assert: (self globalGCsOfPrimitiveNewWithArgWhenGlobalGCsSinceAFailedRoomAre: 2) equals: 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgAtMaxOldSpaceSizeLeavesTheGlobalGCToTheImage [
	"Old space at maxOldSpaceSize with garbage in it: the primitive fails without a global GC of
	 its own; the image's code runs one (Smalltalk garbageCollect) and calls it again, which then
	 finds the room: one global GC in all"

	| class numSlots fullGCs |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	self keepObjectInVMVariable1: memory nilObject. "the fillers are garbage now"
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	memory setMaxOldSpaceSize: memory segmentManager totalBytesInSegments.
	fullGCs := memory statFullGCs.
	self pushNewWithArgFrameFor: class size: numSlots.

	interpreter primitiveNewWithArg.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrNoMemory.
	self assert: memory statFullGCs equals: fullGCs.
	"the image's GC, then its retry"
	memory fullGCGivingBackFreeSpace.
	interpreter initPrimCall.
	interpreter primitiveNewWithArg.
	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots.
	self assert: memory statFullGCs equals: fullGCs + 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgOfMoreThanOldSpaceRunsNoGlobalGC [
	"An object larger than the whole of old space: no global GC can free a chunk that large, so
	 the primitive grows old space for it without running one"

	| class numSlots fullGCs segments |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	memory fullGC.
	numSlots := memory segmentManager totalOldSpaceCapacity // memory wordSize + 64.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	fullGCs := memory statFullGCs.
	segments := memory segmentManager numSegments.
	self pushNewWithArgFrameFor: class size: numSlots.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots.
	self assert: memory statFullGCs equals: fullGCs.
	self assert: memory segmentManager numSegments equals: segments + 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testGlobalGCKeepsALargeEmptySegmentBelowTheShrinkThreshold [
	"shrinkThreshold (vm parameter 24) gates every give-back: with the free space below it, a
	 global GC keeps the empty segment of a large object that became garbage, whether the VM ran
	 the GC on its own or the program asked for it, as before option C"

	| segments obj shrinks |
	memory setHeapGrowthToSizeGCRatio: 0.333333.
	memory fullGC.
	segments := memory segmentManager numSegments.
	self assert: (memory growOldSpaceByAtLeast: memory growHeadroom * 3 callingOperation: 'test') notNil.
	self assert: memory segmentManager numSegments equals: segments + 1.
	obj := self newOldSpaceObjectWithSlots: memory growHeadroom * 3 // memory wordSize - 2.
	self assert: obj notNil.
	memory shrinkThreshold: memory segmentManager totalOldSpaceCapacity * 2.
	shrinks := memory statShrinkMemory.

	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments + 1.
	self assert: memory statShrinkMemory equals: shrinks.

	memory fullGCGivingBackFreeSpace.

	self assert: memory segmentManager numSegments equals: segments + 1.
	self assert: memory statShrinkMemory equals: shrinks
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgOfAnObjectForEdenFailsIntoTheScavenge [
	"An object that eden could hold, when eden is full and old space has no room for it: the
	 primitive fails as before, without growing old space or running a global GC, so that the
	 image's code runs the scavenge that the allocation scheduled (Behavior>>#handleFailingBasicNew:)"

	| class numSlots segments fullGCs |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	self assert: numSlots <= memory maxSlotsForNewSpaceAlloc.
	self pushNewWithArgFrameFor: class size: numSlots.
	memory instVarNamed: 'freeStart' put: memory scavengeThreshold. "eden is full"
	segments := memory segmentManager numSegments.
	fullGCs := memory statFullGCs.

	interpreter primitiveNewWithArg.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrNoMemory.
	self assert: memory needGCFlag.
	self assert: memory statFullGCs equals: fullGCs.
	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgOldSpaceFailsOnABadArgument [
	"basicNewTenured: -1 fails with PrimErrBadArgument (it went on with a size of 0)"

	| class |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self pushNewWithArgFrameFor: class size: -1.

	interpreter primitiveNewWithArgOldSpace.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrBadArgument
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testFullGCGivesBackALargeEmptySegment [
	"One large object (a segment larger than one growth step plus what a global GC may keep)
	 became garbage: the global GC gives back its segment, which, kept whole, would exceed that
	 bound (only whole empty segments go)"

	| segments obj shrinks capacity inUse |
	memory setHeapGrowthToSizeGCRatio: 0.333333.
	memory fullGC.
	"other free space, as giving the segment back must leave growHeadroom free (see
	 testGlobalGCKeepsALargeEmptySegmentWhenLittleOtherFreeSpaceRemains)"
	memory growHeadroom > memory totalFreeOldSpace ifTrue: [
		self assert: (memory growOldSpaceByAtLeast: memory growHeadroom // 2 callingOperation: 'test') notNil.
		[ (self newOldSpaceObjectWithSlots: 1000) notNil ] whileTrue. "garbage: the segment stays at the GC"
		self assert: memory totalFreeOldSpace < memory growHeadroom ].
	segments := memory segmentManager numSegments.
	capacity := memory segmentManager totalOldSpaceCapacity.
	inUse := capacity - memory totalFreeOldSpace.
	self assert: (memory growOldSpaceByAtLeast: memory growHeadroom * 3 callingOperation: 'test') notNil.
	self assert: memory segmentManager numSegments equals: segments + 1.
	"the new segment is larger than growHeadroom plus what the GC may keep (reclaimedSpaceToKeep)"
	self assert: memory segmentManager totalOldSpaceCapacity - capacity
		> (memory growHeadroom + (memory growHeadroom max: (inUse * 0.333333) asInteger)).
	obj := self newOldSpaceObjectWithSlots: memory growHeadroom * 3 // memory wordSize - 2.
	self assert: obj notNil.
	shrinks := memory statShrinkMemory.

	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments.
	self assert: memory statShrinkMemory equals: shrinks + 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgGlobalGCKeepsTheSpaceThatTheMutatorUsed [
	"The global GC that an allocation primitive runs is one of the VM's own: it keeps mapped the
	 grown segment that the mutator just filled with garbage (within reclaimedSpaceToKeep), for
	 the allocations that follow, where an explicit GC (Smalltalk garbageCollect, see
	 testPrimitiveFullGCGivesBackTheSpaceItReclaims) gives it back"

	| class numSlots segments shrinks fullGCs count |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	memory fullGC.
	segments := memory segmentManager numSegments.
	self assert: (memory growOldSpaceByAtLeast: memory totalFreeOldSpace callingOperation: 'test') notNil.
	count := 0.
	[ (self newOldSpaceObjectWithSlots: 1000) notNil ] whileTrue: [ count := count + 1 ].
	self assert: count > 0.
	numSlots := 2000. "no free chunk is that large now"
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	self pushNewWithArgFrameFor: class size: numSlots.
	shrinks := memory statShrinkMemory.
	fullGCs := memory statFullGCs.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots.
	self assert: memory statFullGCs equals: fullGCs + 1.
	self assert: memory statShrinkMemory equals: shrinks.
	self assert: memory segmentManager numSegments equals: segments + 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgGlobalGCKeepsRoomForTwoSuchObjects [
	"A loop of objects larger than reclaimedSpaceToKeep, two per iteration (as collect: then
	 select: of 1e7 elements, 80 MB each): the global GC that the first allocation runs keeps
	 room for twice the object (bytesToKeepForAllocation), so that the second one, beyond the
	 GC ratio too, finds it instead of running a second global GC, which would free nothing"

	| class numSlots objBytes fullGCs count segmentBytes |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	memory fullGC.
	segmentBytes := memory growHeadroom.
	"the garbage of the previous iterations: three segments of one growth step (not larger,
	 so that the compactor saves the first fields in eden: selectSavedFirstFieldsSpace)"
	3 timesRepeat: [
		self assert: (memory growOldSpaceByAtLeast: segmentBytes // 2 callingOperation: 'test') notNil ].
	count := 0.
	[ (self newOldSpaceObjectWithSlots: 1000) notNil ] whileTrue: [ count := count + 1 ].
	self assert: count * 1000 * memory wordSize > (segmentBytes * 2).
	"objects larger than reclaimedSpaceToKeep (the growth step, now a quarter of the segments,
	 since the ratio is 0), two of which do not fit in one segment"
	memory growHeadroom: segmentBytes // 4.
	memory setHeapGrowthToSizeGCRatio: 0.0. "any growth is beyond the ratio"
	objBytes := segmentBytes * 6 // 10.
	numSlots := objBytes // memory wordSize - 2.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	fullGCs := memory statFullGCs.

	self pushNewWithArgFrameFor: class size: numSlots.
	interpreter primitiveNewWithArg.
	self deny: interpreter failed.
	self assert: memory statFullGCs equals: fullGCs + 1.
	"the first object stays on the stack, live"
	self pushNewWithArgFrameFor: class size: numSlots.
	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots.
	self assert: (memory numSlotsOf: (interpreter stackValue: 2)) equals: numSlots. "the first object, under the class (argumentCount is 0 here)"
	self assert: memory statFullGCs equals: fullGCs + 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgOldSpaceBeyondTheGCRatioRunsAGlobalGCAndRetries [
	"primitiveNewWithArgOldSpace (basicNewTenured:, whose image code also falls back on
	 Smalltalk garbageCollect) makes room as primitiveNewWithArg does"

	| class numSlots segments fullGCs newObj |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	self keepObjectInVMVariable1: memory nilObject. "the fillers are garbage now"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	self pushNewWithArgFrameFor: class size: numSlots.
	segments := memory segmentManager numSegments.
	fullGCs := memory statFullGCs.

	interpreter primitiveNewWithArgOldSpace.

	self deny: interpreter failed.
	newObj := interpreter stackTop.
	self assert: (memory numSlotsOf: newObj) equals: numSlots.
	self assert: (memory getMemoryMap isOldObject: newObj).
	self assert: memory statFullGCs equals: fullGCs + 1.
	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgGrowsOldSpaceWithinTheGCRatio [
	"A large Array that no free chunk of old space can hold: primitiveNewWithArg grows old space
	 and answers it, instead of failing (which made the image run a global GC), while the heap
	 stays within heapGrowthToSizeGCRatio of its size at the last global GC"

	| class numSlots segments newObj fullGCs |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	self pushNewWithArgFrameFor: class size: numSlots.
	segments := memory segmentManager numSegments.
	fullGCs := memory statFullGCs.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	newObj := interpreter stackTop.
	self assert: (memory numSlotsOf: newObj) equals: numSlots.
	self assert: (memory getMemoryMap isOldObject: newObj).
	self assert: (memory fetchPointer: numSlots - 1 ofObject: newObj) equals: memory nilObject.
	self assert: memory segmentManager numSegments equals: segments + 1.
	self assert: memory statFullGCs equals: fullGCs "no global GC within the ratio"
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testGrowOldSpace [

	| freespace freespace2 slotsNumber anObjectOop |
	memory fullGC.

	freespace := memory totalFreeOldSpace.
	slotsNumber := freespace / memory wordSize.
	memory
		growOldSpaceByAtLeast: slotsNumber
		callingOperation: 'testGrowOldSpace'.
		
	freespace2 := memory totalFreeOldSpace.
	self assert: freespace * 2 <= freespace2.

	anObjectOop := self newObjectWithSlots: slotsNumber.
	self deny: anObjectOop equals: nil.
	self
		assert: freespace2 - (memory bytesInObject: anObjectOop)
		equals: memory totalFreeOldSpace.

	"The object, garbage now, used the new segment since the previous global GC: the next one
	 keeps the segment (attemptToShrink), and the one after, since nothing used it, gives it back"
	memory fullGC.
	self assert: freespace2 equals: memory totalFreeOldSpace.
	memory fullGC.
	self assert: freespace equals: memory totalFreeOldSpace
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testFullGCGivesBackTheGrownSpaceThatStayedUnused [
	"Old space grew, but nothing used the new segment before the next global GC: that GC gives it back"

	| freespace segments shrinks |
	memory fullGC.
	freespace := memory totalFreeOldSpace.
	segments := memory segmentManager numSegments.
	self assert: (memory growOldSpaceByAtLeast: freespace callingOperation: 'test') notNil.
	self assert: memory segmentManager numSegments equals: segments + 1.
	shrinks := memory statShrinkMemory.

	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments.
	self assert: memory totalFreeOldSpace equals: freespace.
	self assert: memory statShrinkMemory equals: shrinks + 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testFullGCGivesBackABurstBeyondTheSpaceToKeep [
	"A burst of garbage much larger than one growth step and than heapGrowthToSizeGCRatio of the
	 space in use: the global GC that collects it keeps mapped at most the larger of the two
	 (toKeep, see attemptToShrink) beyond what the shrink policy always kept (growHeadroom, and
	 up to one segment more, since only whole segments go), not the whole burst until a second
	 global GC"

	| capacity inUse toKeep segments burst count |
	memory setHeapGrowthToSizeGCRatio: 0.333333. "the default of the VM (initializeObjectMemory:)"
	memory fullGC.
	capacity := memory segmentManager totalOldSpaceCapacity.
	inUse := capacity - memory totalFreeOldSpace.
	toKeep := memory growHeadroom max: (inUse * memory getHeapGrowthToSizeGCRatio) asInteger.
	segments := memory segmentManager numSegments.
	4 timesRepeat: [ "segments of one growth step, as a loop of large allocations grows them;
		 not more, so that the compactor saves the first fields in eden (selectSavedFirstFieldsSpace)"
		self assert: (memory growOldSpaceByAtLeast: memory growHeadroom // 2 callingOperation: 'test') notNil ].
	self assert: memory segmentManager numSegments equals: segments + 4.
	burst := memory segmentManager totalOldSpaceCapacity - capacity.
	self assert: burst >= (toKeep * 3).
	count := 0.
	[ count * 100000 * memory wordSize < (burst * 9 // 10) and: [
		(self newOldSpaceObjectWithSlots: 100000) notNil ] ] whileTrue: [ count := count + 1 ].
	self assert: count * 100000 * memory wordSize >= (burst * 9 // 10). "the garbage of the burst"

	memory fullGC.

	self assert: memory segmentManager totalOldSpaceCapacity - capacity
		<= (memory growHeadroom * 2 + toKeep).

	memory fullGC.

	self assert: memory segmentManager totalOldSpaceCapacity - capacity
		<= (memory growHeadroom * 2)
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveFullGCGivesBackTheSpaceItReclaims [
	"A global GC that the program asks for (Smalltalk garbageCollect) gives back to the OS every
	 empty segment beyond the headroom, including the one that the mutator just filled with
	 garbage: only the global GCs that the VM runs on its own keep part of it"

	| freespace segments count |
	memory fullGC.
	freespace := memory totalFreeOldSpace.
	segments := memory segmentManager numSegments.
	self assert: (memory growOldSpaceByAtLeast: freespace callingOperation: 'test') notNil.
	count := 0.
	[ (self newOldSpaceObjectWithSlots: 1000) notNil ] whileTrue: [ count := count + 1 ].
	self assert: count * 1000 * memory wordSize > freespace.
	interpreter push: memory nilObject.

	interpreter primitiveFullGC.

	self deny: interpreter failed.
	self assert: memory segmentManager numSegments equals: segments.
	self assert: memory totalFreeOldSpace equals: freespace
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testFullGCKeepsTheGrownSpaceThatTheMutatorUsed [
	"Old space grew and the mutator filled the new segment with objects that are garbage at the
	 next global GC.  That GC keeps the segment, for the mutator will likely need the space again
	 (unmapping it made a loop of large allocations fault in fresh pages on most of them); the
	 global GC after it, since nothing used the segment in between, gives it back."

	| freespace segments shrinks count |
	memory fullGC.
	freespace := memory totalFreeOldSpace.
	segments := memory segmentManager numSegments.
	self assert: (memory growOldSpaceByAtLeast: freespace callingOperation: 'test') notNil.
	self assert: memory segmentManager numSegments equals: segments + 1.
	count := 0.
	[ (self newOldSpaceObjectWithSlots: 1000) notNil ] whileTrue: [ count := count + 1 ].
	self assert: count * 1000 * memory wordSize > freespace. "the objects used the new segment"
	shrinks := memory statShrinkMemory.

	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments + 1.
	self assert: memory statShrinkMemory equals: shrinks.
	self assert: memory totalFreeOldSpace > freespace.

	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments.
	self assert: memory totalFreeOldSpace equals: freespace.
	self assert: memory statShrinkMemory equals: shrinks + 1
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testMournQueue [

	| roots keyObj ephemeronObj |

	roots := self newArrayWithSlots: 1.
	self keepObjectInVMVariable1: roots.	

	keyObj := self newObjectWithSlots: 1.
	ephemeronObj := self newOldEphemeronObjectWithSlots: 1.
	memory storePointer: 0 ofObject: ephemeronObj withValue: keyObj.
	memory storePointer: 0 ofObject: roots withValue: ephemeronObj.

	memory fullGC.
	
	self assert: memory dequeueMourner equals: ephemeronObj.
	self assert: memory dequeueMourner equals: nil.
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testMournQueue2 [

	| roots keyObj ephemeronObj keyObj2 ephemeronObj2 |

	"This test covers a diferent path in the CG code than testMournQueue."

	roots := self newArrayWithSlots: 3.
	self keepObjectInVMVariable1: roots.	

	keyObj := self newObjectWithSlots: 1.
	ephemeronObj := self newOldEphemeronObjectWithSlots: 1.
	memory storePointer: 0 ofObject: ephemeronObj withValue: keyObj.
	memory storePointer: 0 ofObject: roots withValue: ephemeronObj.

	keyObj2 := self newObjectWithSlots: 1.
	ephemeronObj2 := self newOldEphemeronObjectWithSlots: 1.
	memory storePointer: 0 ofObject: ephemeronObj2 withValue: keyObj2.
	memory storePointer: 1 ofObject: roots withValue: keyObj2.
	memory storePointer: 2 ofObject: roots withValue: ephemeronObj2.

	memory fullGC.
	
	self assert: memory dequeueMourner equals: ephemeronObj.
	self assert: memory dequeueMourner equals: nil.
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testMultiPageMournQueue [

	"This test Fires more ephemerons than those that fit in a single page of the mourn queue.
	All ephemerons should be put in the mourn queue.
	The mourn queue should grow with new pages to make them all fit.
	Then we test we can extract all the objects from the queue"	

	| ephemeronKey ephemeronContainer mourned numberJustOverLimit |
	self createEphemeronClass.
	numberJustOverLimit := objectStackLimit + 1.

	ephemeronKey := self newZeroSizedObject.
	ephemeronContainer := self newArrayWithSlots: numberJustOverLimit.
	1 to: numberJustOverLimit do: [ :i | | ephemeronObjectOop |
		ephemeronObjectOop := self newEphemeronObject.
		memory
			storePointer: 0 "zero based"
			ofObject: ephemeronObjectOop
			withValue: ephemeronKey.
		memory
			storePointer: i - 1 "zero based"
			ofObject: ephemeronContainer
			withValue: ephemeronObjectOop
	 ].
	"Force object to not be collected by putting them in special variables"
	self keepObjectInVMVariable1: ephemeronContainer.

	self assert: memory validObjStacks.
	memory fullGC.

	mourned := 0.
	[ memory dequeueMourner notNil ] whileTrue: [ mourned := mourned + 1 ].
	self
		assert: mourned
		equals: numberJustOverLimit
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testNewRootEphemeronHoldsAnotherEphemeronAsKeyThenFullGC [

	| ephemeron1 ephemeron2 |

	ephemeron1 := self newEphemeronObjectWithSlots: 5.
	self keepObjectInVMVariable1: ephemeron1.
	ephemeron2 := self newEphemeronObjectWithSlots: 3.
	self keepObjectInVMVariable2: ephemeron2.
	memory storePointer: 0 ofObject: ephemeron1 withValue: ephemeron2.
	
	memory setCheckForLeaks: 63 "all".
	memory fullGC
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testNewRootEphemeronHoldsOldNonRootEphemeronAsNonKeyThenFullGC [

	| ephemeron1 ephemeron2 |

	ephemeron1 := self newEphemeronObjectWithSlots: 17.
	self keepObjectInVMVariable1: ephemeron1.
	ephemeron2 := self newOldEphemeronObjectWithSlots: 7.
	memory storePointer: 1 "Not the key" ofObject: ephemeron1 withValue: ephemeron2.
	
	memory setCheckForLeaks: 63 "all".
	memory fullGC
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testNewRootEphemeronIsHeldsByOldNonRootEphemeronAsNonKeyThenFullGC [

	| ephemeron1 ephemeron2 |

	ephemeron1 := self newEphemeronObjectWithSlots: 6.
	self keepObjectInVMVariable1: ephemeron1.
	memory fullGC.
	ephemeron1 := self keptObjectInVMVariable1.
	
	ephemeron2 := self newOldEphemeronObjectWithSlots: 15.
	memory storePointer: 10 "Not the key" ofObject: ephemeron2 withValue: ephemeron1.
	
	memory setCheckForLeaks: 63 "all".
	memory fullGC
]

{ #category : 'ephemerons' }
VMSpurOldSpaceGarbageCollectorTest >> testPageLimitMournQueue [

	"This test Fires more ephemerons than those that fit in a single page of the mourn queue.
	All ephemerons should be put in the mourn queue.
	The mourn queue should grow with new pages to make them all fit.
	Then we test we can extract all the objects from the queue"	

	| ephemeronKey ephemeronContainer mourned objStackLimit numberJustBelowLimit |
	self createEphemeronClass.
	numberJustBelowLimit := objectStackLimit - 1.
	
	ephemeronKey := self newZeroSizedObject.
	ephemeronContainer := self newArrayWithSlots: numberJustBelowLimit.
	objStackLimit := numberJustBelowLimit.
	1 to: objStackLimit do: [ :i | | ephemeronObjectOop |
		ephemeronObjectOop := self newEphemeronObject.
		memory
			storePointer: 0 "zero based"
			ofObject: ephemeronObjectOop
			withValue: ephemeronKey.
		memory
			storePointer: i - 1 "zero based"
			ofObject: ephemeronContainer
			withValue: ephemeronObjectOop
	 ].
	"Force object to not be collected by putting them in special variables"
	self keepObjectInVMVariable1: ephemeronContainer.

	self assert: memory validObjStacks.
	memory compactor recordMovements.
	memory fullGC.

	mourned := 0.
	[ memory dequeueMourner notNil ] whileTrue: [ mourned := mourned + 1 ].
	self
		assert: mourned
		equals: objStackLimit
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> whileTheOSRefusesMemoryDo: aBlock [
	"Run aBlock while the simulated OS maps no more memory (VMRefusingMemoryManager), so that
	 old space cannot grow.  Answer how many allocations it refused."

	| map original refusing |
	map := memory getMemoryMap.
	original := map memoryManager.
	refusing := VMRefusingMemoryManager on: original.
	map memoryManager: refusing.
	aBlock ensure: [ map memoryManager: original ].
	^ refusing refusals
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> failPrimitiveNewWithArgOf: class size: numSlots [
	"Call primitiveNewWithArg for an Array that old space cannot hold while the OS refuses more
	 memory (it fails with PrimErrNoMemory), as for an allocation that runs out of memory, then
	 leave the stack as it was"

	| refusals |
	self pushNewWithArgFrameFor: class size: numSlots.
	refusals := self whileTheOSRefusesMemoryDo: [ interpreter primitiveNewWithArg ].
	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrNoMemory.
	interpreter initPrimCall.
	interpreter pop: 2.
	^ refusals
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgOfAnotherSizeRunsAGlobalGCAfterAFailedRoom [
	"The primitive's global GC found no room for an object and the OS refused to grow old space;
	 the image's code then ran its own GC (the failed room counts it).  A large allocation of
	 another size that no free chunk holds runs a global GC of the VM again, instead of growing
	 old space without one until two more global GCs run (fullGCsAtFailedRoom held for any size)"

	| class numSlots fullGCs segments |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	fullGCs := memory statFullGCs.
	self failPrimitiveNewWithArgOf: class size: numSlots.
	self assert: memory statFullGCs equals: fullGCs + 1.
	memory fullGCGivingBackFreeSpace. "the image's GC (Behavior>>#handleFailingBasicNew:)"
	self keepObjectInVMVariable1: memory nilObject. "then the fillers became garbage"
	segments := memory segmentManager numSegments.
	fullGCs := memory statFullGCs.
	self pushNewWithArgFrameFor: class size: numSlots + 100.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots + 100.
	self assert: memory statFullGCs equals: fullGCs + 1.
	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgRunsGlobalGCsAgainAfterACaughtOutOfMemory [
	"An object larger than all of old space that the OS refuses (as `ByteArray new: 1 << 40` in a
	 handler for OutOfMemory), then a loop of large objects, each dropped before the next one:
	 the VM's global GCs collect them, so old space grows once, not at every object (the failed
	 room held the GCs back until two more global GCs, and old space grew without bound)"

	| class numSlots fullGCs segments hugeSlots |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	self fillOldSpaceWithLiveObjectsAndCollect.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	"objects of more than half a growth step: two do not fit in one segment"
	numSlots := memory growHeadroom * 6 // 10 // memory wordSize.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	hugeSlots := numSlots * 4.
	self assert: hugeSlots * memory wordSize > memory segmentManager totalOldSpaceCapacity.
	self failPrimitiveNewWithArgOf: class size: hugeSlots.
	memory fullGCGivingBackFreeSpace. "the image's GC, then its growMemoryByAtLeast: fails too"
	self whileTheOSRefusesMemoryDo: [
		self assert: (memory growOldSpaceByAtLeast: hugeSlots * memory wordSize callingOperation: 'test') isNil ].
	self assert: memory segmentManager totalOldSpaceCapacity < (hugeSlots * memory wordSize).
	segments := memory segmentManager numSegments.
	fullGCs := memory statFullGCs.

	5 timesRepeat: [
		self pushNewWithArgFrameFor: class size: numSlots.
		interpreter primitiveNewWithArg.
		self deny: interpreter failed.
		self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots.
		interpreter pop: 2 ]. "drop it"

	"the first object is larger than old space was: it grows at once (no GC can make room); each
	 later one runs a global GC, which collects the one before"
	self assert: memory segmentManager numSegments equals: segments + 1.
	self assert: memory statFullGCs equals: fullGCs + 4
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgAsksTheOSOnceUntilTheNextGlobalGC [
	"The OS refused to grow old space for an object: until the next global GC, the primitive does
	 not ask it again for that object (the image's code calls the primitive again before its GC:
	 each refused request costs tens of milliseconds of address-space probing); after a GC it asks"

	| class hugeSlots |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	memory fullGC.
	hugeSlots := memory segmentManager totalOldSpaceCapacity // memory wordSize + 64.
	memory setMaxSlotsForNewSpaceAlloc: hugeSlots - 2. "(isOldSpaceOnlyAllocation:)"

	self assert: (self failPrimitiveNewWithArgOf: class size: hugeSlots) equals: 1.
	self assert: (self failPrimitiveNewWithArgOf: class size: hugeSlots) equals: 0.
	self assert: (self failPrimitiveNewWithArgOf: class size: hugeSlots + 1) equals: 0.

	memory fullGCGivingBackFreeSpace.

	self assert: (self failPrimitiveNewWithArgOf: class size: hugeSlots) equals: 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgRunsOneGlobalGCBeforeTheImagesOneWhenTheOSRefuses [
	"An object that old space could hold after a GC, everything live, and the OS refuses to grow
	 old space, as Behavior>>#handleFailingBasicNew: and its OutOfMemory meet it: the primitive (in
	 basicNew:) runs one global GC and asks the OS once; called again at once (in
	 handleFailingBasicNew:), neither; the image's GC and growMemoryByAtLeast: (which fails, and
	 signals OutOfMemory); a handler resumes it and basicNew: calls the primitive again: neither,
	 since nothing changed.  Two global GCs and two requests to the OS in all."

	| class numSlots fullGCs refusals |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	fullGCs := memory statFullGCs.

	refusals := self failPrimitiveNewWithArgOf: class size: numSlots.
	self assert: memory statFullGCs equals: fullGCs + 1.
	refusals := refusals + (self failPrimitiveNewWithArgOf: class size: numSlots).
	self assert: memory statFullGCs equals: fullGCs + 1.
	memory fullGCGivingBackFreeSpace.
	refusals := refusals + (self whileTheOSRefusesMemoryDo: [
		self assert: (memory growOldSpaceByAtLeast: numSlots * memory wordSize callingOperation: 'test') isNil ]).
	refusals := refusals + (self failPrimitiveNewWithArgOf: class size: numSlots).

	self assert: memory statFullGCs equals: fullGCs + 2.
	self assert: refusals equals: 2
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgForgetsAFailedRoomOnceItMakesRoom [
	"The primitive found no room for an object (failedRoomBytes), then made room for another one:
	 the next time it finds no room for an object of the first size, it runs its own global GC
	 again, however few global GCs ran since"

	| class numSlots fullGCs holder index |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	numSlots := self fillOldSpaceWithLiveObjectsAndCollect.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	self failPrimitiveNewWithArgOf: class size: numSlots.
	"another object, which the primitive makes room for (growing old space after a GC)"
	self pushNewWithArgFrameFor: class size: numSlots + 100.
	interpreter primitiveNewWithArg.
	self deny: interpreter failed.
	"fill the space that it grew with objects that it holds, so that there is no room again"
	holder := interpreter stackTop.
	index := 0.
	#( 100000 10000 1000 100 10 ) do: [ :n | | filler |
		[ (filler := self newOldSpaceObjectWithSlots: n) notNil ] whileTrue: [
			memory storePointer: index ofObject: holder withValue: filler.
			index := index + 1 ] ].
	self keepObjectInVMVariable1: memory nilObject. "the first fillers are garbage now"
	fullGCs := memory statFullGCs.
	self pushNewWithArgFrameFor: class size: numSlots.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: memory statFullGCs equals: fullGCs + 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgGivesBackTheSegmentsThatCannotHoldTheObjectBeforeGrowing [
	"The primitive's global GC finds no chunk for an object larger than one growth step: the empty
	 segments of one step that it kept mapped for the object (room for twice it) cannot hold it.
	 It gives them back, as the image's explicit GC would (all free space beyond growHeadroom),
	 before old space grows for the object"

	| class numSlots segments count |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	self fillOldSpaceWithLiveObjectsAndCollect.
	segments := memory segmentManager numSegments.
	"two segments of one growth step, filled with garbage"
	2 timesRepeat: [
		self assert: (memory growOldSpaceByAtLeast: memory growHeadroom // 2 callingOperation: 'test') notNil ].
	count := 0.
	[ (self newOldSpaceObjectWithSlots: 1000) notNil ] whileTrue: [ count := count + 1 ].
	self assert: count * 1000 * memory wordSize > memory growHeadroom.
	self assert: memory segmentManager numSegments equals: segments + 2.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	numSlots := memory growHeadroom * 3 // 2 // memory wordSize.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	self pushNewWithArgFrameFor: class size: numSlots.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots.
	"one of the two went: the GC keeps growHeadroom free, as an explicit GC; the third holds the object"
	self assert: memory segmentManager numSegments equals: segments + 2
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testGlobalGCKeepsALargeEmptySegmentWhenLittleOtherFreeSpaceRemains [
	"An object of about one growth step became garbage in a segment of its own (larger than what
	 the GC may keep, reclaimedSpaceToKeep, here growHeadroom, but not larger than that plus
	 growHeadroom), and little other free space remains: the global GC keeps the segment, since
	 giving it back would leave less than growHeadroom free (the scavenger would map a fresh
	 segment in the same GC, sufficientSpaceAfterGC:, and an allocation primitive's GC would find
	 no room)"

	| segments obj bigSize |
	self fillOldSpaceWithLiveObjectsAndCollect.
	self assert: memory totalFreeOldSpace < memory growHeadroom.
	segments := memory segmentManager numSegments.
	bigSize := memory growOldSpaceByAtLeast: memory growHeadroom + 64 callingOperation: 'test'.
	self assert: bigSize > memory growHeadroom.
	self assert: bigSize <= (memory growHeadroom * 2).
	obj := self newOldSpaceObjectWithSlots: bigSize // memory wordSize - 64.
	self assert: obj notNil.

	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments + 1.
	self assert: memory totalFreeOldSpace >= memory growHeadroom
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testGlobalGCGivesBackAnEmptySegmentBeyondOneGrowthStepWhenLittleOtherFreeSpaceRemains [
	"A large object became garbage in a segment of its own, larger than what the GC may keep
	 (reclaimedSpaceToKeep, here growHeadroom) plus growHeadroom, and little other free space
	 remains: the global GC gives the segment back all the same (a one-off 240 MB Array must not
	 keep its 256 MB segment mapped), even if the scavenger then maps a fresh one"

	| segments obj bigSize |
	self fillOldSpaceWithLiveObjectsAndCollect.
	self assert: memory totalFreeOldSpace < memory growHeadroom.
	segments := memory segmentManager numSegments.
	bigSize := memory growOldSpaceByAtLeast: memory growHeadroom * 3 callingOperation: 'test'.
	self assert: bigSize > (memory growHeadroom * 2).
	obj := self newOldSpaceObjectWithSlots: memory growHeadroom * 3 // memory wordSize - 2.
	self assert: obj notNil.

	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments.
	self assert: memory totalFreeOldSpace < memory growHeadroom
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testGlobalGCGivesBackAnEmptySegmentLargerThanTheSpaceToKeep [
	"An empty segment larger than what a global GC of the VM may keep (reclaimedSpaceToKeep, here
	 growHeadroom) but not larger than that plus growHeadroom: the GC gives it back (it kept it)"

	| obj sizes bigSize |
	memory setHeapGrowthToSizeGCRatio: 0.0. "the GC may keep growHeadroom"
	memory fullGC.
	"free space beyond the segment: one unused growth step"
	self assert: (memory growOldSpaceByAtLeast: memory growHeadroom // 2 callingOperation: 'test') notNil.
	"a segment of more than one growth step, filled by one object"
	bigSize := memory growOldSpaceByAtLeast: memory growHeadroom + 64 callingOperation: 'test'.
	self assert: bigSize > memory growHeadroom.
	self assert: bigSize <= (memory growHeadroom * 2).
	obj := self newOldSpaceObjectWithSlots: bigSize // memory wordSize - 64.
	self assert: obj notNil.

	memory fullGC.

	sizes := (0 to: memory segmentManager numSegments - 1) collect: [ :i |
		(memory segmentManager segments at: i) segSize ].
	self deny: (sizes includes: bigSize)
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewMethodReadsTheClassAgainAfterTheGlobalGC [
	"A CompiledMethod too large for eden and for any free chunk, with garbage below its class and
	 a live object after it, and the OS refuses to grow old space: the primitive's global GC slides
	 the class down, and the failure code comes from the class where it is now (the primitive read
	 the class from before the GC and failed with PrimErrBadReceiver, or worse)"

	| garbage class live bytecodeCount fullGCs |
	memory fullGC.
	garbage := self newOldSpaceObjectWithSlots: 1000.
	self assert: garbage notNil.
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory firstCompiledMethodFormat.
	memory ensureBehaviorHash: class.
	live := self newOldSpaceObjectWithSlots: 1000.
	self assert: live notNil.
	0 to: 999 do: [ :i | memory storePointerUnchecked: i ofObject: live withValue: (memory integerObjectOf: 0) ].
	self keepObjectInVMVariable2: live.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	"more than any free chunk, less than old space (so that the primitive runs a global GC)"
	bytecodeCount := memory segmentManager totalOldSpaceCapacity - (memory wordSize * 100).
	self assert: bytecodeCount > memory totalFreeOldSpace.
	interpreter push: class; push: (memory integerObjectOf: bytecodeCount); push: (memory integerObjectOf: 0).
	interpreter argumentCount: 2.
	fullGCs := memory statFullGCs.

	self whileTheOSRefusesMemoryDo: [ interpreter primitiveNewMethod ].

	self assert: memory statFullGCs equals: fullGCs + 1.
	self deny: (interpreter stackValue: 2) equals: class. "it moved"
	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrNoMemory
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewMethodOfMoreThanMaxSlotsForAllocRunsNoGlobalGC [
	"A CompiledMethod larger than any object can be: the primitive fails at once, without a global
	 GC that could not help"

	| class fullGCs bytecodeCount |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory firstCompiledMethodFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	bytecodeCount := memory maxSlotsForAlloc + 1 * memory wordSize.
	(memory isIntegerValue: bytecodeCount) ifFalse: [
		^ self skip: 'no SmallInteger names a method that large (32 bits)' ].
	interpreter push: class; push: (memory integerObjectOf: bytecodeCount); push: (memory integerObjectOf: 0).
	interpreter argumentCount: 2.
	fullGCs := memory statFullGCs.

	interpreter primitiveNewMethod.

	self assert: interpreter failed.
	self assert: memory statFullGCs equals: fullGCs
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgOldSpaceFailsOnANilArgumentWithoutRoom [
	"basicNewTenured: nil with no free chunk left: the primitive fails with PrimErrBadArgument and
	 leaves the stack alone (it pushed an object, and the fallback code ran on a corrupted frame)"

	| class sp |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	memory fullGC.
	#( 100000 1000 10 1 ) do: [ :n | [ (self newOldSpaceObjectWithSlots: n) notNil ] whileTrue ].
	interpreter push: class; push: memory nilObject.
	interpreter argumentCount: 1.
	sp := interpreter stackPointer.

	interpreter primitiveNewWithArgOldSpace.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrBadArgument.
	self assert: interpreter stackPointer equals: sp.
	self assert: interpreter stackTop equals: memory nilObject
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> primitiveNewOfASmallObjectOnEdenOverflowWithRatio: ratio [
	"Eden full up to the scavenge threshold, no free chunk in old space, and a 4-slot object: the
	 primitive fails into the image's code, which runs the scavenge that the allocation scheduled,
	 without a global GC or a growth of old space (makeRoomInOldSpaceFor: is for objects too large
	 for eden only)"

	| class fullGCs segments |
	class := self newClassInOldSpaceWithSlots: 4 instSpec: memory nonIndexablePointerFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	memory setHeapGrowthToSizeGCRatio: ratio.
	memory fullGC.
	[ memory freeStart + 1000 < memory scavengeThreshold ] whileTrue: [ self newObjectWithSlots: 100 ].
	[ memory freeStart + 16 <= memory scavengeThreshold ] whileTrue: [ self newObjectWithSlots: 1 ].
	"old space left with no chunk for 4 slots (in 32 bits a chunk of exactly that size stayed after
	 the 1-slot fill, and the object went there: the test did not reach the primitive's retry)"
	#( 100000 1000 10 4 1 ) do: [ :n | [ (self newOldSpaceObjectWithSlots: n) notNil ] whileTrue ].
	interpreter push: class.
	interpreter argumentCount: 0.
	fullGCs := memory statFullGCs.
	segments := memory segmentManager numSegments.

	interpreter primitiveNew.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrNoMemory.
	self assert: memory needGCFlag.
	self assert: memory statFullGCs equals: fullGCs.
	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewOfASmallObjectOnEdenOverflowFailsIntoTheScavenge [

	self primitiveNewOfASmallObjectOnEdenOverflowWithRatio: 0.0
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewOfASmallObjectOnEdenOverflowWithinTheRatioFailsIntoTheScavenge [

	self primitiveNewOfASmallObjectOnEdenOverflowWithRatio: 10.0
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgTakesNoChunkOneAllocationUnitLargerAsRoom [
	"After the primitive's global GC, the largest free chunk is one allocation unit larger than the
	 object: it cannot hold it (a split must leave a free chunk of two units at least,
	 allocateOldSpaceChunkOfBytes:), so the primitive grows old space instead of retrying into a
	 failure"

	| class numSlots largest unit |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	self fillOldSpaceWithLiveObjectsAndCollect.
	unit := memory allocationUnit.
	largest := memory bytesInObject: memory findLargestFreeChunk.
	numSlots := largest // memory wordSize.
	[ numSlots > 0 and: [
		(memory byteSizeOfInstanceOf: class withIndexableSlots: numSlots errInto: [ :e | self fail ])
			> (largest - unit) ] ] whileTrue: [ numSlots := numSlots - 1 ].
	(memory byteSizeOfInstanceOf: class withIndexableSlots: numSlots errInto: [ :e | self fail ])
		= (largest - unit) ifFalse: [ ^ self skip: 'no Array of exactly one unit less' ].
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	memory setHeapGrowthToSizeGCRatio: 0.0.
	self pushNewWithArgFrameFor: class size: numSlots.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testSnapshotGCGivesBackTheSpaceItReclaims [
	"The global GC of a snapshot gives back every empty segment beyond the headroom, as an
	 explicit GC (testPrimitiveFullGCGivesBackTheSpaceItReclaims): a snapshot taken right after a
	 burst of garbage does not keep the burst mapped"

	| freespace segments count |
	memory fullGC.
	freespace := memory totalFreeOldSpace.
	segments := memory segmentManager numSegments.
	self assert: (memory growOldSpaceByAtLeast: freespace callingOperation: 'test') notNil.
	count := 0.
	[ (self newOldSpaceObjectWithSlots: 1000) notNil ] whileTrue: [ count := count + 1 ].
	self assert: count * 1000 * memory wordSize > freespace.

	memory garbageCollectForSnapshot.

	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testReleasingAnEmptySegmentMayLeaveExactlyTheFreeSpaceToKeep [
	"Giving an empty segment back takes its free chunk, segSize - bridgeSize bytes, out of the free
	 space: a segment whose release leaves exactly minFree goes (the check counted segSize, and
	 kept it)"

	| segments segSize minFree |
	memory setHeapGrowthToSizeGCRatio: 0.0.
	memory fullGC.
	segments := memory segmentManager numSegments.
	segSize := memory growOldSpaceByAtLeast: memory growHeadroom callingOperation: 'test'.
	self assert: segSize notNil.
	self assert: memory segmentManager numSegments equals: segments + 1.
	minFree := memory totalFreeOldSpace - (segSize - memory bridgeSize).

	self assert: (memory segmentManager
			 releaseEmptySegmentsLargerThan: segSize - 1
			 keepingFree: minFree
			 largerOnesKeepingFree: minFree).

	self assert: memory segmentManager numSegments equals: segments.
	self assert: memory totalFreeOldSpace equals: minFree
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testExplicitGCGivesBackNothingThatLeavesLessThanTheLowSpaceThreshold [
	"An empty segment of one growth step, a little other free space, and lowSpaceThreshold above
	 that little: an explicit GC (all free space beyond growHeadroom) keeps the segment, since
	 giving it back would leave less than lowSpaceThreshold free (it shrank by at least
	 growHeadroom whenever more than growHeadroom was free)"

	| segments |
	memory fullGC.
	self assert: (memory growOldSpaceByAtLeast: memory growHeadroom // 2 callingOperation: 'test') notNil.
	segments := memory segmentManager numSegments.
	self assert: memory totalFreeOldSpace > memory growHeadroom.
	self assert: memory totalFreeOldSpace < (memory growHeadroom * 2).
	memory lowSpaceThreshold: memory totalFreeOldSpace - (memory growHeadroom // 4).

	memory fullGCGivingBackFreeSpace.

	self assert: memory segmentManager numSegments equals: segments.
	self assert: memory totalFreeOldSpace >= (memory instVarNamed: 'lowSpaceThreshold')
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testRaisingMaxOldSpaceSizeForgetsARefusedGrowth [
	"Under a maxOldSpaceSize (vm parameter 67), growing old space for an object failed (here the
	 OS refused; in the simulator a refusal by the limit itself signals its logError: first); an
	 OutOfMemory handler then raises the limit, here to none, to retry: the refusal is forgotten,
	 so that the allocation primitive asks for the growth again instead of skipping it until the
	 next global GC (growthFailedSinceLastGlobalGCFor:).  Raising it to a higher limit forgets it
	 too."

	| numBytes limit |
	memory fullGC.
	numBytes := memory growHeadroom * 2.
	limit := memory segmentManager totalBytesInSegments + (memory growHeadroom * 8).
	memory setMaxOldSpaceSize: limit.
	self whileTheOSRefusesMemoryDo: [
		self assert: (memory growOldSpaceByAtLeast: numBytes callingOperation: 'test') isNil ].
	self assert: (memory growthFailedSinceLastGlobalGCFor: numBytes).
	memory setMaxOldSpaceSize: limit * 2.
	self deny: (memory growthFailedSinceLastGlobalGCFor: numBytes).
	self whileTheOSRefusesMemoryDo: [
		self assert: (memory growOldSpaceByAtLeast: numBytes callingOperation: 'test') isNil ].
	self assert: (memory growthFailedSinceLastGlobalGCFor: numBytes).

	memory setMaxOldSpaceSize: 0.

	self deny: (memory growthFailedSinceLastGlobalGCFor: numBytes).
	self assert: (memory growOldSpaceByAtLeast: numBytes callingOperation: 'test') notNil
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgOldSpaceOnANegativeSizeLeavesTheStackAlone [
	"basicNewTenured: -1 with free space in old space: the primitive fails with PrimErrBadArgument
	 and leaves the stack alone (it pushed an empty instance, then failed, and the image's
	 fallback code ran on a corrupted frame)"

	| class sp |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	memory fullGC.
	self assert: memory totalFreeOldSpace > 0.
	interpreter push: class; push: (memory integerObjectOf: -1).
	interpreter argumentCount: 1.
	sp := interpreter stackPointer.

	interpreter primitiveNewWithArgOldSpace.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrBadArgument.
	self assert: interpreter stackPointer equals: sp.
	self assert: interpreter stackTop equals: (memory integerObjectOf: -1)
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> primitiveNewWithArgOfASmallArrayOnEdenOverflowWithRatio: ratio [
	"primitiveNewOfASmallObjectOnEdenOverflowWithRatio:, for new: 4 (primitiveNewWithArg): an
	 Array that eden can hold, on a full eden and with no free chunk in old space, runs no global
	 GC and grows nothing; the image's code runs the scavenge that the allocation scheduled"

	| class fullGCs segments |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	memory setHeapGrowthToSizeGCRatio: ratio.
	memory fullGC.
	[ memory freeStart + 1000 < memory scavengeThreshold ] whileTrue: [ self newObjectWithSlots: 100 ].
	[ memory freeStart + 16 <= memory scavengeThreshold ] whileTrue: [ self newObjectWithSlots: 1 ].
	"old space left with no chunk for 4 slots (in 32 bits a chunk of exactly that size stayed after
	 the 1-slot fill, and the Array went there: the test did not reach the primitive's retry)"
	#( 100000 1000 10 4 1 ) do: [ :n | [ (self newOldSpaceObjectWithSlots: n) notNil ] whileTrue ].
	self pushNewWithArgFrameFor: class size: 4.
	interpreter argumentCount: 1.
	fullGCs := memory statFullGCs.
	segments := memory segmentManager numSegments.

	interpreter primitiveNewWithArg.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrNoMemory.
	self assert: memory needGCFlag.
	self assert: memory statFullGCs equals: fullGCs.
	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgOfASmallArrayOnEdenOverflowFailsIntoTheScavenge [

	self primitiveNewWithArgOfASmallArrayOnEdenOverflowWithRatio: 0.0
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgOfASmallArrayOnEdenOverflowWithinTheRatioFailsIntoTheScavenge [

	self primitiveNewWithArgOfASmallArrayOnEdenOverflowWithRatio: 10.0
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> twoGarbageSegmentsAndAPrimitiveNewWithArgFor: class [
	"As testPrimitiveNewWithArgGivesBackTheSegmentsThatCannotHoldTheObjectBeforeGrowing: old space
	 full of live objects, then two segments of one growth step filled with garbage, the GC ratio
	 at 0, and the frame of primitiveNewWithArg for an Array of one and a half growth steps.
	 Answer the number of segments before the two."

	| numSlots segments count |
	self fillOldSpaceWithLiveObjectsAndCollect.
	segments := memory segmentManager numSegments.
	2 timesRepeat: [
		self assert: (memory growOldSpaceByAtLeast: memory growHeadroom // 2 callingOperation: 'test') notNil ].
	count := 0.
	[ (self newOldSpaceObjectWithSlots: 1000) notNil ] whileTrue: [ count := count + 1 ].
	self assert: count * 1000 * memory wordSize > memory growHeadroom.
	self assert: memory segmentManager numSegments equals: segments + 2.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	numSlots := memory growHeadroom * 3 // 2 // memory wordSize.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	self pushNewWithArgFrameFor: class size: numSlots.
	^ segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgKeepsTheSegmentsBeforeGrowingBelowTheShrinkThreshold [
	"As testPrimitiveNewWithArgGivesBackTheSegmentsThatCannotHoldTheObjectBeforeGrowing, but with
	 shrinkThreshold (vm parameter 24) above the free space: the primitive gives back none of the
	 empty segments before it grows old space for the object, as the explicit GC would not"

	| class segments |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	segments := self twoGarbageSegmentsAndAPrimitiveNewWithArgFor: class.
	memory shrinkThreshold: memory segmentManager totalOldSpaceCapacity * 2.

	interpreter primitiveNewWithArg.

	self deny: interpreter failed.
	self assert: memory segmentManager numSegments equals: segments + 3
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgAtMaxOldSpaceSizeLeavesTheSegmentsToTheImagesGC [
	"As testPrimitiveNewWithArgGivesBackTheSegmentsThatCannotHoldTheObjectBeforeGrowing, but with
	 maxOldSpaceSize one growth step above the size of old space, less than the object needs: the
	 primitive fails before any global GC of its own (it cannot grow old space; giving the
	 segments back is left to the image), with the two segments still mapped; the image's
	 explicit GC gives back the free space beyond growHeadroom, and its retry then grows old
	 space for the object within the limit"

	| class segments fullGCs |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	segments := self twoGarbageSegmentsAndAPrimitiveNewWithArgFor: class.
	memory setMaxOldSpaceSize: memory segmentManager totalBytesInSegments + memory growHeadroom.
	fullGCs := memory statFullGCs.

	interpreter primitiveNewWithArg.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrNoMemory.
	self assert: memory statFullGCs equals: fullGCs.
	self assert: memory segmentManager numSegments equals: segments + 2.
	"the image's GC, then its retry"
	memory fullGCGivingBackFreeSpace.
	self assert: memory segmentManager numSegments < (segments + 2).
	interpreter initPrimCall.
	interpreter primitiveNewWithArg.
	self deny: interpreter failed.
	self assert: memory segmentManager totalBytesInSegments <= memory maxOldSpaceSize
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testSettingMaxOldSpaceSizeWithoutRaisingItKeepsARefusedGrowth [
	"The OS refused to grow old space for an object; image code then writes vm parameter 67
	 without raising the limit (the same 0, as code that saves and restores the parameter does,
	 or a lower limit): the refusal is kept until the next global GC, so that an allocation
	 primitive does not ask the OS again for what it just refused (it cleared the latch on every
	 write: agy's review of workflow 5, gc A5)"

	| numBytes |
	memory fullGC.
	numBytes := memory growHeadroom * 2.
	self whileTheOSRefusesMemoryDo: [
		self assert: (memory growOldSpaceByAtLeast: numBytes callingOperation: 'test') isNil ].
	self assert: (memory growthFailedSinceLastGlobalGCFor: numBytes).

	memory setMaxOldSpaceSize: 0.
	self assert: (memory growthFailedSinceLastGlobalGCFor: numBytes).
	memory setMaxOldSpaceSize: memory segmentManager totalBytesInSegments * 4.
	self assert: (memory growthFailedSinceLastGlobalGCFor: numBytes).
	memory setMaxOldSpaceSize: memory segmentManager totalBytesInSegments * 2.
	self assert: (memory growthFailedSinceLastGlobalGCFor: numBytes).

	memory fullGC.
	self deny: (memory growthFailedSinceLastGlobalGCFor: numBytes)
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgGivesBackTheSegmentsBelowTheShrinkThresholdWhenGrowingIsRefused [
	"As testPrimitiveNewWithArgKeepsTheSegmentsBeforeGrowingBelowTheShrinkThreshold: the two empty
	 segments stay mapped before the growth, since the free space is below shrinkThreshold; but
	 the growth is refused (in WebAssembly: the free ranges of the old-space window are too small,
	 because such a segment sits in the hole a large one left).  The primitive then gives back
	 the free space beyond growHeadroom whatever shrinkThreshold, and grows again: the object is
	 allocated instead of an OutOfMemory (agy's review of workflow 5, gc A2.3)"

	| class segments map original refusing |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	segments := self twoGarbageSegmentsAndAPrimitiveNewWithArgFor: class.
	memory shrinkThreshold: memory segmentManager totalOldSpaceCapacity * 2.
	map := memory getMemoryMap.
	original := map memoryManager.
	refusing := VMRefusingMemoryManager on: original.
	refusing refuseOnly: 1.
	map memoryManager: refusing.

	[ interpreter primitiveNewWithArg ] ensure: [ map memoryManager: original ].

	self assert: refusing refusals equals: 1.
	self deny: interpreter failed.
	"one of the two went (growHeadroom stays free); the third holds the object"
	self assert: memory segmentManager numSegments equals: segments + 2.
	self deny: (memory growthFailedSinceLastGlobalGCFor: memory growHeadroom)
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testGlobalGCKeepsALargeEmptySegmentWhoseReleaseLeavesLessThanTheLowSpaceThreshold [
	"As testGlobalGCGivesBackAnEmptySegmentBeyondOneGrowthStepWhenLittleOtherFreeSpaceRemains, but
	 with lowSpaceThreshold above the little other free space: the global GC keeps the segment,
	 since giving it back would leave less than lowSpaceThreshold free, and the scavenger would
	 then signal the low-space semaphore with memory to spare (agy's review of workflow 5, gc A1)"

	| segments obj bigSize otherFree |
	self fillOldSpaceWithLiveObjectsAndCollect.
	self assert: memory totalFreeOldSpace < memory growHeadroom.
	otherFree := memory totalFreeOldSpace.
	segments := memory segmentManager numSegments.
	bigSize := memory growOldSpaceByAtLeast: memory growHeadroom * 3 callingOperation: 'test'.
	self assert: bigSize > (memory growHeadroom * 2).
	"(set while the segment is free: a threshold above the free space grows old space)"
	memory lowSpaceThreshold: otherFree + 64.
	obj := self newOldSpaceObjectWithSlots: memory growHeadroom * 3 // memory wordSize - 2.
	self assert: obj notNil.

	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments + 1.
	self assert: memory totalFreeOldSpace >= (memory instVarNamed: 'lowSpaceThreshold')
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> primitiveNewWithArgFor: class size: numSlots [
	"primitiveNewWithArg for an Array of numSlots slots, which must succeed; then drop it (it is
	 garbage at the next global GC)"

	self pushNewWithArgFrameFor: class size: numSlots.
	interpreter primitiveNewWithArg.
	self deny: interpreter failed.
	self assert: (memory numSlotsOf: interpreter stackTop) equals: numSlots.
	interpreter pop: 1
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgKeepsTheLargeEmptySegmentThatHoldsItsObject [
	"A large object became garbage in a segment of its own, larger than what the GC may keep plus
	 growHeadroom, and little other free space remains; an allocation primitive's global GC, for
	 an object that the segment can hold but the other free space cannot, keeps the segment and
	 allocates the object there: it gave it back, found no room, and grew old space for the object
	 at once (agy's review of workflow 5, gc A2.2)"

	| class numSlots bigSize capacity grows |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	self fillOldSpaceWithLiveObjectsAndCollect.
	self assert: memory totalFreeOldSpace < memory growHeadroom.
	bigSize := memory growOldSpaceByAtLeast: memory growHeadroom * 3 callingOperation: 'test'.
	self assert: bigSize > (memory growHeadroom * 2).
	self assert: (self newOldSpaceObjectWithSlots: memory growHeadroom * 3 // memory wordSize - 2) notNil.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	"more than the other free space; the GC keeps room for twice it, which with growHeadroom
	 leaves the segment larger than that"
	numSlots := memory totalFreeOldSpace + (memory growHeadroom // 4) // memory wordSize.
	self assert: numSlots * memory wordSize * 2 + memory growHeadroom < bigSize.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	capacity := memory segmentManager totalOldSpaceCapacity.
	grows := memory statGrowMemory.

	self primitiveNewWithArgFor: class size: numSlots.

	self assert: memory segmentManager totalOldSpaceCapacity equals: capacity.
	self assert: memory statGrowMemory equals: grows
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testGlobalGCKeepsALargeEmptySegmentWhileALoopAllocatesInItAgain [
	"A loop allocates, through primitiveNewWithArg, an Array larger than what a global GC may keep
	 plus growHeadroom, which becomes garbage before the next automatic global GC.  The first such
	 GC gives its segment back (variant S2: a one-off burst does not stay mapped); the next Array
	 grows old space again for a segment as large; from then on the automatic GCs keep the
	 segment, and the next Arrays reuse it instead of mapping and faulting in a fresh one and
	 running a global GC that frees nothing (agy's review of workflow 5, gc A2.1: +47 % to +79 %
	 against M and base).  Once the segment stays unused for a whole cycle, the next global GC
	 gives it back"

	| class numSlots segments capacity |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	self fillOldSpaceWithLiveObjectsAndCollect.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	segments := memory segmentManager numSegments.
	numSlots := memory growHeadroom * 3 // memory wordSize - 64.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"

	self primitiveNewWithArgFor: class size: numSlots.
	self assert: memory segmentManager numSegments equals: segments + 1.
	memory fullGC. "an automatic one"
	self assert: memory segmentManager numSegments equals: segments.
	self primitiveNewWithArgFor: class size: numSlots.
	self assert: memory segmentManager numSegments equals: segments + 1.
	capacity := memory segmentManager totalOldSpaceCapacity.

	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments + 1.
	self primitiveNewWithArgFor: class size: numSlots.
	self assert: memory segmentManager totalOldSpaceCapacity equals: capacity.
	memory fullGC. "its Array was in use in this cycle"
	self assert: memory segmentManager numSegments equals: segments + 1.
	memory fullGC. "unused for a whole cycle"
	self assert: memory segmentManager numSegments equals: segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testPrimitiveNewWithArgGrowsOldSpaceWithinTheRatioPlusOneGrowthStep [
	"An Array beyond heapGrowthToSizeGCRatio of the heap at the last global GC, but within that
	 plus growHeadroom (the free space that a global GC keeps beyond the ratio), and larger than
	 any free chunk: the primitive grows old space for it without a global GC (it ran one with
	 growHeadroom still free, in the middle of every call of P15's bench-pipe W2-eager-interval;
	 agy's review of workflow 5, gc A3).  A ratio of 0 still runs the global GC"

	| class numSlots fullGCs heapSize |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	self fillOldSpaceWithLiveObjectsAndCollect.
	heapSize := memory instVarNamed: 'heapSizeAtPreviousGC'.
	"two empty growth steps: old space holds more than the Array, no chunk holds it"
	2 timesRepeat: [
		self assert: (memory growOldSpaceByAtLeast: memory growHeadroom // 2 callingOperation: 'test') notNil ].
	numSlots := (heapSize * memory getHeapGrowthToSizeGCRatio) asInteger + (memory growHeadroom * 19 // 20)
		            // memory wordSize.
	self assert: numSlots * memory wordSize > memory growHeadroom.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	fullGCs := memory statFullGCs.

	self primitiveNewWithArgFor: class size: numSlots.

	self assert: memory statFullGCs equals: fullGCs.
	memory setHeapGrowthToSizeGCRatio: 0.0.
	self primitiveNewWithArgFor: class size: numSlots.
	self assert: memory statFullGCs equals: fullGCs + 1
]

{ #category : 'helpers' }
VMSpurOldSpaceGarbageCollectorTest >> loopOfLargeArraysOf: numSlots for: class [
	"As testGlobalGCKeepsALargeEmptySegmentWhileALoopAllocatesInItAgain: allocate, through
	 primitiveNewWithArg, an Array of numSlots slots, drop it, run an automatic global GC (which
	 gives its segment back), then allocate one again (old space grows for it again: a loop),
	 drop it and run an automatic global GC, which keeps the segment.  Answer the number of
	 segments before the loop."

	| segments |
	memory setHeapGrowthToSizeGCRatio: 0.0.
	segments := memory segmentManager numSegments.
	memory setMaxSlotsForNewSpaceAlloc: numSlots - 2. "(isOldSpaceOnlyAllocation:)"
	self primitiveNewWithArgFor: class size: numSlots.
	memory fullGC.
	self assert: memory segmentManager numSegments equals: segments.
	self primitiveNewWithArgFor: class size: numSlots.
	memory fullGC.
	self assert: memory segmentManager numSegments equals: segments + 1.
	^ segments
]

{ #category : 'tests' }
VMSpurOldSpaceGarbageCollectorTest >> testExplicitGCEndsALoopOfLargeAllocations [
	"After a loop of large allocations, an explicit GC ends the loop's state (when it gives the
	 loop's segment back, no GC finds that segment empty later, and the state stayed set: a later
	 one-off burst kept its segment mapped, agy's round 2 on 6f3e6b64e): a later Array of the
	 same size goes back at the automatic GC that collects it"

	| class numSlots segments |
	class := self newClassInOldSpaceWithSlots: 0 instSpec: memory arrayFormat.
	memory ensureBehaviorHash: class.
	self keepObjectInVMVariable2: class.
	self fillOldSpaceWithLiveObjectsAndCollect.
	numSlots := memory growHeadroom * 2 // memory wordSize.
	segments := self loopOfLargeArraysOf: numSlots for: class.
	"the loop's last Array, garbage when the explicit GC starts"
	self primitiveNewWithArgFor: class size: numSlots.

	memory fullGCGivingBackFreeSpace.
	self primitiveNewWithArgFor: class size: numSlots.
	self assert: memory segmentManager numSegments equals: segments + 1.
	memory fullGC.

	self assert: memory segmentManager numSegments equals: segments
]
