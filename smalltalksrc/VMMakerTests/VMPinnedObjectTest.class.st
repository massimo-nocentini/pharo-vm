Class {
	#name : 'VMPinnedObjectTest',
	#superclass : 'VMSpurInitializedOldSpaceTest',
	#category : 'VMMakerTests-MemoryTests',
	#package : 'VMMakerTests',
	#tag : 'MemoryTests'
}

{ #category : 'helper' }
VMPinnedObjectTest >> installSymbolHierarchyAndDNU [
	| symbolSuperclass byteSymbolClass byteSymbolClassIndex wideSymbolClass wideSymbolClassIndex dnuSym |
	symbolSuperclass := self newClassInOldSpaceWithSlots: 0 instSpec: memory nonIndexablePointerFormat.
	memory ensureBehaviorHash: symbolSuperclass.
	byteSymbolClass := self newClassInOldSpaceWithSlots: 0 instSpec: memory firstByteFormat.
	memory storePointer: 0 ofObject: byteSymbolClass withValue: symbolSuperclass.
	byteSymbolClassIndex := memory ensureBehaviorHash: byteSymbolClass.
	wideSymbolClass := self newClassInOldSpaceWithSlots: 0 instSpec: memory firstLongFormat.
	memory storePointer: 0 ofObject: wideSymbolClass withValue: symbolSuperclass.
	wideSymbolClassIndex := memory ensureBehaviorHash: wideSymbolClass.
	dnuSym := self
		newOldSpaceObjectWithSlots: 1
		format: memory firstByteFormat
		classIndex: byteSymbolClassIndex.
	memory splObj: SelectorDoesNotUnderstand put: dnuSym.
	^ { byteSymbolClassIndex. wideSymbolClassIndex }
]

{ #category : 'helper' }
VMPinnedObjectTest >> lastAliveObject [
	^ self keptObjectInVMVariable2
]

{ #category : 'helper' }
VMPinnedObjectTest >> lastPinnedObject [
	^ self keptObjectInVMVariable1
]

{ #category : 'helper' }
VMPinnedObjectTest >> newAliveObject [
	| newAliveObject |
	newAliveObject := self newOldSpaceObjectWithSlots: 1.
	memory storePointer: 0 ofObject: newAliveObject withValue: self keptObjectInVMVariable2.
	self keepObjectInVMVariable2: newAliveObject.
	^ newAliveObject
]

{ #category : 'helper' }
VMPinnedObjectTest >> newDeadObject [
	^ self newOldSpaceObjectWithSlots: 1
]

{ #category : 'helper' }
VMPinnedObjectTest >> newKeptPinnedObject [
	| newPinned |
	newPinned := self newOldSpaceObjectWithSlots: 1.
	memory pinObject: newPinned.
	memory storePointer: 0 ofObject: newPinned withValue: self keptObjectInVMVariable1.
	self keepObjectInVMVariable1: newPinned.
	^ newPinned
]

{ #category : 'testCompactor' }
VMPinnedObjectTest >> testAllocatingObjectAfterAPinObjectShouldSlideAtStartOfOldSpace [
	| aliveObject destination shouldBeFreed aliveHash |
	"D = Dead
	P = Pinned
	A = Alive
	F = Free
	scenario : 
	before : D D P D A -
	after : A F P -"
	memory fullGC.
	"should allocate two objects to fill two free chunks"
	self keepObjectInVMVariable2: self newDeadObject. 
	self keepObjectInVMVariable3: self newDeadObject. 


	destination := self newDeadObject. 
	shouldBeFreed := self newDeadObject.
	self newKeptPinnedObject.
	self newDeadObject.
	aliveObject := self newAliveObject.
	aliveHash := memory hashBitsOf: aliveObject.
	
	memory fullGC.
	
	self assert: (memory hashBitsOf: destination) equals: aliveHash.
	self assert: self lastAliveObject equals: destination.
	self assert: (memory isFreeObject: shouldBeFreed)
]

{ #category : 'testCompactor' }
VMPinnedObjectTest >> testAllocatingObjectAfterAPinObjectShouldSlideBeforeLastPinnedObject [
	| aliveObject destination |
	"D = Dead
	P = Pinned
	A = Alive
	F = Free
	scenario : 
	before : D P D A -
	after : A P -
	"
	memory fullGC.
	"should allocate two objects to fill two free chunks"
	self keepObjectInVMVariable2: self newDeadObject. 
	self keepObjectInVMVariable3: self newDeadObject. 

	
	destination := self newDeadObject.
	self newKeptPinnedObject.	
	self newDeadObject.	
	aliveObject := self newAliveObject.
	
	memory fullGC.
	
	self assert: (memory isForwarded: aliveObject).
	self assert: self lastAliveObject equals: destination.
]

{ #category : 'testCompactor' }
VMPinnedObjectTest >> testAllocatingObjectAfterManyPinnedObjectShouldSlideAtStartOfOldSpace [
	| aliveObject destination shouldBeFreed |
	"D = Dead
	P = Pinned
	A = Alive
	F = Free
	scenario : 
	before : D D P P D A -
	after : A F P P -"
	memory fullGC.
	"should allocate two objects to fill two free chunks"
	self keepObjectInVMVariable2: self newDeadObject. 
	self keepObjectInVMVariable3: self newDeadObject. 

	
	destination := self newDeadObject. 
	shouldBeFreed := self newDeadObject.
	self newKeptPinnedObject.	
	self newKeptPinnedObject.	
	self newDeadObject.
	aliveObject := self newAliveObject.
	
	memory fullGC.
	
	self assert: (memory isForwarded: aliveObject).
	self assert: self lastAliveObject equals: destination.
	self assert: (memory isFreeObject: shouldBeFreed)
]

{ #category : 'testCompactor' }
VMPinnedObjectTest >> testAllocatingObjectAfterManyPinnedObjectShouldSlideBeforeFirstPinned [
	| aliveObject destination |
	"D = Dead
	P = Pinned
	A = Alive
	F = Free
	scenario : 
	before : D P P D A -
	after : A P P -"
	memory fullGC.
	"should allocate two objects to fill two free chunks"
	self keepObjectInVMVariable2: self newDeadObject. 
	self keepObjectInVMVariable3: self newDeadObject. 

	
	destination := self newDeadObject.
	self newKeptPinnedObject.
	self newKeptPinnedObject.
	self newDeadObject.
	aliveObject := self newAliveObject.
	
	memory fullGC.
	
	self assert: (memory isForwarded: aliveObject).
	self assert: self lastAliveObject equals: destination.
]

{ #category : 'testCompactor' }
VMPinnedObjectTest >> testAllocatingObjectAfterTwoPinObjectShouldSlideAtStartOfOldSpace [
	| aliveObject destination shouldBeFreed |
	"D = Dead
	P = Pinned
	A = Alive
	F = Free
	scenario : 
	before : D P D P D A -
	after : A P F P -"
	memory fullGC.
	"should allocate two objects to fill two free chunks"
	self keepObjectInVMVariable2: self newDeadObject. 
	self keepObjectInVMVariable3: self newDeadObject. 


	destination := self newDeadObject .
	self newKeptPinnedObject.
	shouldBeFreed := self newDeadObject.
	self newKeptPinnedObject.
	self newDeadObject.
	aliveObject := self newAliveObject.
	
	memory fullGC.
	
	self assert: (memory isForwarded: aliveObject).
	self assert: self lastAliveObject equals: destination.
	self assert: (memory isFreeObject: shouldBeFreed)
]

{ #category : 'testCompactor' }
VMPinnedObjectTest >> testAllocatingObjectRightAfterPinnedShouldMoveItOnFirstDead [
	| destination aliveObject aliveObjectHash |
	"D = Dead
	P = Pinned
	A = Alive
	F = Free
	scenario : 
	before : D P A-
	after : D P A-"

	"The garbage collector frees objects only if there is objects to moved
	So this object should still be dead"	
	memory fullGC.
	destination := self newDeadObject.
	self newKeptPinnedObject.
	aliveObject := self newAliveObject.
	aliveObjectHash := memory rawHashBitsOf: aliveObject.
	
	memory fullGC.
	
	self assert: aliveObjectHash equals: (memory rawHashBitsOf: destination).
	"After the last pinned object, there is now the free tree chunk, which is a big object"
	self assert: (memory isFreeObject: (memory objectAfter: self lastPinnedObject)).
]

{ #category : 'tests' }
VMPinnedObjectTest >> testBecomeEffectFlagsForBitmapIsZero [
	| bitmap |
	self installSymbolHierarchyAndDNU.
	bitmap := self
		newObjectWithSlots: 1
		format: memory firstLongFormat
		classIndex: ClassBitmapCompactIndex.
	self assert: (memory becomeEffectFlagsFor: bitmap) equals: 0
]

{ #category : 'tests' }
VMPinnedObjectTest >> testBecomeEffectFlagsForBoxedFloat64IsZero [
	| boxedFloat |
	self installSymbolHierarchyAndDNU.
	boxedFloat := self
		newObjectWithSlots: (8 // memory wordSize)
		format: memory firstLongFormat
		classIndex: ClassFloatCompactIndex.
	self assert: (memory becomeEffectFlagsFor: boxedFloat) equals: 0
]

{ #category : 'tests' }
VMPinnedObjectTest >> testBecomeEffectFlagsForByteArrayIsZero [
	| byteArray |
	self installSymbolHierarchyAndDNU.
	byteArray := self
		newObjectWithSlots: 1
		format: memory firstByteFormat
		classIndex: ClassByteArrayCompactIndex.
	self assert: (memory becomeEffectFlagsFor: byteArray) equals: 0
]

{ #category : 'tests' }
VMPinnedObjectTest >> testBecomeEffectFlagsForByteStringIsZero [
	| byteString |
	self installSymbolHierarchyAndDNU.
	byteString := self
		newObjectWithSlots: 1
		format: memory firstByteFormat
		classIndex: ClassByteStringCompactIndex.
	self assert: (memory becomeEffectFlagsFor: byteString) equals: 0
]

{ #category : 'tests' }
VMPinnedObjectTest >> testBecomeEffectFlagsForByteSymbolIsBecameSymbolFlag [
	| byteSymbolClassIndex sym |
	byteSymbolClassIndex := self installSymbolHierarchyAndDNU first.
	sym := self
		newObjectWithSlots: 1
		format: memory firstByteFormat
		classIndex: byteSymbolClassIndex.
	self
		assert: (memory becomeEffectFlagsFor: sym)
		equals: (SpurMemoryManager bindingOf: #BecameSymbolFlag) value
]

{ #category : 'tests' }
VMPinnedObjectTest >> testBecomeEffectFlagsForWideSymbolIsBecameSymbolFlag [
	| wideSymbolClassIndex wideSym |
	wideSymbolClassIndex := self installSymbolHierarchyAndDNU second.
	wideSym := self
		newObjectWithSlots: 1
		format: memory firstLongFormat
		classIndex: wideSymbolClassIndex.
	self
		assert: (memory becomeEffectFlagsFor: wideSym)
		equals: (SpurMemoryManager bindingOf: #BecameSymbolFlag) value
]

{ #category : 'tests' }
VMPinnedObjectTest >> testBecomeEffectFlagsForWideSymbolWhenClassIsForwarded [
	| wideSymbolClassIndex wideSym wideSymbolClass newWideSymbolClass |
	wideSymbolClassIndex := self installSymbolHierarchyAndDNU second.
	wideSym := self
		newObjectWithSlots: 1
		format: memory firstLongFormat
		classIndex: wideSymbolClassIndex.
	wideSymbolClass := memory classOrNilAtIndex: wideSymbolClassIndex.
	newWideSymbolClass := self newClassInOldSpaceWithSlots: 0 instSpec: memory firstLongFormat.
	memory storePointer: 0 ofObject: newWideSymbolClass withValue: (memory superclassOf: wideSymbolClass).
	memory forward: wideSymbolClass to: newWideSymbolClass.
	self
		assert: (memory becomeEffectFlagsFor: wideSym)
		equals: (SpurMemoryManager bindingOf: #BecameSymbolFlag) value
]

{ #category : 'tests' }
VMPinnedObjectTest >> testBecomeEffectFlagsForWordArrayAndFloat32ArrayIsZero [
	| otherSuper wordClass wordClassIndex wordObj |
	self installSymbolHierarchyAndDNU.
	otherSuper := self newClassInOldSpaceWithSlots: 0 instSpec: memory nonIndexablePointerFormat.
	memory ensureBehaviorHash: otherSuper.
	wordClass := self newClassInOldSpaceWithSlots: 0 instSpec: memory firstLongFormat.
	memory storePointer: 0 ofObject: wordClass withValue: otherSuper.
	wordClassIndex := memory ensureBehaviorHash: wordClass.
	wordObj := self
		newObjectWithSlots: 2
		format: memory firstLongFormat
		classIndex: wordClassIndex.
	self assert: (memory becomeEffectFlagsFor: wordObj) equals: 0
]

{ #category : 'tests' }
VMPinnedObjectTest >> testPinANewObjectShouldMoveItToTheOldSpace [
	"if we follow the forwarder, the object is in the old space"
	| obj |
	obj := self newObjectWithSlots: 0.
	self keepObjectInVMVariable1: obj.
	memory pinObject: obj.
	
	self assert: (memory isInOldSpace: (memory followForwarded: obj))
]

{ #category : 'tests' }
VMPinnedObjectTest >> testPinANewObjectShouldMoveItToTheOldSpaceAndLeaveAForwarderBehind [
	| obj |
	obj := self newObjectWithSlots: 0.
	self keepObjectInVMVariable1: obj.
	memory pinObject: obj.
	
	self assert: (memory isForwarded: obj)
]

{ #category : 'tests' }
VMPinnedObjectTest >> testPinByteSymbolFlushesForwardedSelectorFromMethodCache [
	| byteSymbolClassIndex oldSym newSym specialSelectors receiverClass classTag fakeMethod |
	byteSymbolClassIndex := self installSymbolHierarchyAndDNU first.
	oldSym := self
		newObjectWithSlots: 1
		format: memory firstByteFormat
		classIndex: byteSymbolClassIndex.
	specialSelectors := self newOldSpaceObjectWithSlots: 2.
	memory storePointer: 0 ofObject: specialSelectors withValue: oldSym.
	memory storePointer: 1 ofObject: specialSelectors withValue: (memory integerObjectOf: 0).
	memory splObj: SpecialSelectors put: specialSelectors.

	receiverClass := self newClassInOldSpaceWithSlots: 0 instSpec: memory nonIndexablePointerFormat.
	classTag := memory ensureBehaviorHash: receiverClass.
	fakeMethod := self newOldSpaceObjectWithSlots: 1.
	interpreter messageSelector: oldSym.
	interpreter newMethod: fakeMethod.
	interpreter addNewMethodToCache: receiverClass.

	self assert: (interpreter lookupInMethodCacheSel: oldSym classTag: classTag).

	newSym := memory pinObject: oldSym.

	self assert: (memory isForwarded: oldSym).
	self assert: newSym equals: (memory followForwarded: oldSym).
	self assert: (memory isPinned: newSym).
	self deny: (interpreter lookupInMethodCacheSel: oldSym classTag: classTag).
	self
		assert: (memory fetchPointer: 0 ofObject: specialSelectors)
		equals: newSym
]

{ #category : 'tests' }
VMPinnedObjectTest >> testPinnedObjectShouldNotBeMovedByGC [
	| pinned |
	self newOldSpaceObjectWithSlots: 0. "deadObject, that differenciate the start of the old space to the pin"	

	pinned := self newObjectWithSlots: 0.
	memory pinObject: pinned.
	self keepObjectInVMVariable1: (memory followForwarded: pinned).
	
	memory fullGC.
	
	self assert: (memory isForwarded: self keptObjectInVMVariable1) not.
]
