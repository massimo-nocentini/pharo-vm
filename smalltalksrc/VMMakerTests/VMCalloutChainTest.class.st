"
I check that loading an image empties the chain of the processes suspended in same-thread callouts (special object SuspendedProcessInCallout, index 11).

A snapshot taken while a same-thread callout is in progress (for example from inside a callback) saves that chain. In the new session the C frames of those callouts do not exist, so `StackInterpreter>>#initializeInterpreter:` resets the slot to nil after the special objects are read.

The processes of that chain are linked through their NextLinkIndex (`pushSameThreadCalloutSuspendedProcess:`). The load unlinks them too (`StackInterpreter>>#emptyTheCalloutChain`): `addLastLink:toList:` expects the NextLinkIndex of a process that the image resumes to be nil.

I save an image whose slot holds a chain of process-like objects and load it again on a simulated StackInterpreter. The CoInterpreter runs the same method (it does not override it, which I check too); its simulator needs libunicorn, so it is not loaded here.
"
Class {
	#name : 'VMCalloutChainTest',
	#superclass : 'VMAbstractImageFormatTest',
	#pools : [
		'VMObjectIndices'
	],
	#category : 'VMMakerTests-ImageFormat',
	#package : 'VMMakerTests',
	#tag : 'ImageFormat'
}

{ #category : 'helpers' }
VMCalloutChainTest >> chainOf: processes [
	"Link processes (process-like objects) through NextLinkIndex in their order, as successive pushSameThreadCalloutSuspendedProcess: link them, and answer the first"

	processes overlappingPairsDo: [ :each :next |
		memory storePointer: NextLinkIndex ofObject: each withValue: next ].
	memory storePointer: NextLinkIndex ofObject: processes last withValue: memory nilObject.
	^ processes first
]

{ #category : 'helpers' }
VMCalloutChainTest >> chainOfTwoProcesses [
	"Answer the first of two process-like objects linked through NextLinkIndex, as pushSameThreadCalloutSuspendedProcess: links them"

	^ self chainOf: { self newProcess. self newProcess }
]

{ #category : 'helpers' }
VMCalloutChainTest >> keep: oops [
	"Keep oops across the save and the load in an Array in slot 8 of the special objects (SmalltalkDictionary, unused by the VM)"

	| array |
	array := self newOldSpaceArrayWithSlots: oops size.
	oops withIndexDo: [ :each :i | memory storePointer: i - 1 ofObject: array withValue: each ].
	memory splObj: 8 put: array
]

{ #category : 'helpers' }
VMCalloutChainTest >> kept: index [
	"Answer the oop kept at index by keep:, after the load"

	^ memory fetchPointer: index - 1 ofObject: (memory splObj: 8)
]

{ #category : 'utilities' }
VMCalloutChainTest >> loadImage [

	| builder |
	builder := VMSimulatedEnvironmentBuilder new.
	builder
		interpreterClass: self interpreterClass;
		objectMemoryClass: self memoryClass;
		initializationOptions: self initializationOptions , { #CloneOnGC. false. #CloneOnScavenge. false };
		wordSize: self wordSize;
		useComposedImageFormatAsDefault: useComposedImageFormat.
	builder doBuildSimulator.

	interpreter := builder interpreter.
	memory := builder objectMemory.

	interpreter openOn: self imageFileName extraMemory: 0
]

{ #category : 'helpers' }
VMCalloutChainTest >> newProcess [

	^ self newOldSpaceObjectWithSlots: 4
]

{ #category : 'utilities' }
VMCalloutChainTest >> saveImage [

	memory garbageCollectForSnapshot.
	self assert: interpreter successful.
	super saveImage.
	memory postSnapshot
]

{ #category : 'tests' }
VMCalloutChainTest >> testCoInterpreterLoadsWithTheSameMethod [

	self
		assert: (CoInterpreter lookupSelector: #initializeInterpreter:)
		equals: StackInterpreter >> #initializeInterpreter:.
	self
		assert: (CogVMSimulatorLSB lookupSelector: #initializeInterpreter:)
		equals: StackInterpreter >> #initializeInterpreter:
]

{ #category : 'tests' }
VMCalloutChainTest >> testLoadingAnImageEmptiesTheCalloutChain [

	memory splObj: SuspendedProcessInCallout put: self chainOfTwoProcesses.
	self deny: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject.

	self saveImage.
	self loadImage.

	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject
]

{ #category : 'tests' }
VMCalloutChainTest >> testLoadingAnImageKeepsTheOtherSpecialObjects [
	"The chain is saved with the image: only the load empties it. Slot 8 of the special objects (SmalltalkDictionary, unused by the VM) holds the same chain and keeps it"

	| chain |
	chain := self chainOfTwoProcesses.
	memory splObj: SuspendedProcessInCallout put: chain.
	memory splObj: 8 put: chain.

	self saveImage.
	self assert: (memory splObj: SuspendedProcessInCallout) equals: (memory splObj: 8).
	self loadImage.

	chain := memory splObj: 8.
	self deny: chain equals: memory nilObject.
	self assert: (memory isPointersNonImm: chain).
	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject
]

{ #category : 'tests' }
VMCalloutChainTest >> testLoadingAnImageStopsAtWhatCannotBeAProcess [
	"A chain that ends in an object without pointer slots (a corrupt slot): the processes before it are unlinked, the object is left as it is"

	| process bytes |
	process := self newProcess.
	bytes := self newOldByteObjectOfSize: 16.
	memory storeByte: 0 ofObject: bytes withValue: 42.
	memory storePointer: NextLinkIndex ofObject: process withValue: bytes.
	memory splObj: SuspendedProcessInCallout put: process.
	self keep: { process. bytes }.

	self saveImage.
	self loadImage.

	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject.
	self assert: (memory fetchPointer: NextLinkIndex ofObject: (self kept: 1)) equals: memory nilObject.
	self assert: (memory fetchByte: 0 ofObject: (self kept: 2)) equals: 42
]

{ #category : 'tests' }
VMCalloutChainTest >> testLoadingAnImageUnlinksACyclicCalloutChain [
	"A corrupt chain that loops (a -> b -> a): the load still terminates and unlinks both"

	| a b |
	a := self newProcess.
	b := self newProcess.
	memory storePointer: NextLinkIndex ofObject: a withValue: b.
	memory storePointer: NextLinkIndex ofObject: b withValue: a.
	memory splObj: SuspendedProcessInCallout put: a.
	self keep: { a. b }.

	self saveImage.
	self loadImage.

	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject.
	1 to: 2 do: [ :i |
		self assert: (memory fetchPointer: NextLinkIndex ofObject: (self kept: i)) equals: memory nilObject ]
]

{ #category : 'tests' }
VMCalloutChainTest >> testLoadingAnImageUnlinksTheProcessesOfTheCalloutChain [
	"Each process of the saved chain comes back with a nil NextLinkIndex, as popSameThreadCalloutSuspendedProcess would leave it: addLastLink:toList: expects that if the image resumes it"

	| processes |
	processes := (1 to: 3) collect: [ :i | self newProcess ].
	memory splObj: SuspendedProcessInCallout put: (self chainOf: processes).
	self keep: processes.
	self deny: (memory fetchPointer: NextLinkIndex ofObject: processes first) equals: memory nilObject.

	self saveImage.
	self loadImage.

	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject.
	1 to: 3 do: [ :i |
		self deny: (self kept: i) equals: memory nilObject.
		self assert: (memory fetchPointer: NextLinkIndex ofObject: (self kept: i)) equals: memory nilObject ]
]

{ #category : 'tests' }
VMCalloutChainTest >> testLoadingAnImageWithAnEmptyCalloutChain [

	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject.

	self saveImage.
	self loadImage.

	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject
]
