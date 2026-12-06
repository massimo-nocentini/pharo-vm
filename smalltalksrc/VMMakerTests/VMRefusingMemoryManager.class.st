"
I stand for an OS that refuses to map any more memory, as one out of memory or address space does: I answer nil to every allocation (as the platform's sqAllocateMemory answers 0) and pass every other message to the simulated memory manager I wrap.

A test installs me in the memory map for what it runs (VMSpurOldSpaceGarbageCollectorTest>>#whileTheOSRefusesMemoryDo:), so that growing old space fails as on a real OS that has none left.
"
Class {
	#name : 'VMRefusingMemoryManager',
	#superclass : 'Object',
	#instVars : [
		'memoryManager',
		'refusals',
		'refusalsLeft'
	],
	#category : 'VMMakerTests-MemoryTests',
	#package : 'VMMakerTests',
	#tag : 'MemoryTests'
}

{ #category : 'instance creation' }
VMRefusingMemoryManager class >> on: aMemoryManager [

	^ self new setMemoryManager: aMemoryManager
]

{ #category : 'allocating' }
VMRefusingMemoryManager >> allocate: desiredSize desiredPosition: desiredPosition [
	"The OS has no memory left (or, after refuseOnly:, none for that many allocations)"

	refusalsLeft ifNotNil: [
		refusalsLeft = 0 ifTrue: [
			^ memoryManager allocate: desiredSize desiredPosition: desiredPosition ].
		refusalsLeft := refusalsLeft - 1 ].
	refusals := refusals + 1.
	^ nil
]

{ #category : 'accessing' }
VMRefusingMemoryManager >> refuseOnly: aNumber [
	"Refuse only the next aNumber allocations, then map memory again (as the WebAssembly window
	 does once the segments that block a free range have gone)"

	refusalsLeft := aNumber
]

{ #category : 'reflective operations' }
VMRefusingMemoryManager >> doesNotUnderstand: aMessage [

	^ aMessage sendTo: memoryManager
]

{ #category : 'accessing' }
VMRefusingMemoryManager >> memoryManager [

	^ memoryManager
]

{ #category : 'accessing' }
VMRefusingMemoryManager >> refusals [
	"How many allocations I refused"

	^ refusals
]

{ #category : 'initialization' }
VMRefusingMemoryManager >> setMemoryManager: aMemoryManager [

	memoryManager := aMemoryManager.
	refusals := 0
]
