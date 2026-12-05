"
I check that loading an image empties the chain of the processes suspended in same-thread callouts (special object SuspendedProcessInCallout, index 11).

A snapshot taken while a same-thread callout is in progress (for example from inside a callback) saves that chain. In the new session the C frames of those callouts do not exist, so `StackInterpreter>>#initializeInterpreter:` resets the slot to nil after the special objects are read.

I save an image whose slot holds a chain of two process-like objects and load it again on a simulated StackInterpreter. The CoInterpreter runs the same method (it does not override it, which I check too); its simulator needs libunicorn, so it is not loaded here.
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
VMCalloutChainTest >> chainOfTwoProcesses [
	"Answer the first of two process-like objects linked through NextLinkIndex, as pushSameThreadCalloutSuspendedProcess: links them"

	| first second |
	second := self newOldSpaceObjectWithSlots: 4.
	first := self newOldSpaceObjectWithSlots: 4.
	memory storePointer: NextLinkIndex ofObject: second withValue: memory nilObject.
	memory storePointer: NextLinkIndex ofObject: first withValue: second.
	^ first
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
	self loadImage.

	chain := memory splObj: 8.
	self deny: chain equals: memory nilObject.
	self deny: (memory fetchPointer: NextLinkIndex ofObject: chain) equals: memory nilObject.
	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject
]

{ #category : 'tests' }
VMCalloutChainTest >> testLoadingAnImageWithAnEmptyCalloutChain [

	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject.

	self saveImage.
	self loadImage.

	self assert: (memory splObj: SuspendedProcessInCallout) equals: memory nilObject
]
