Class {
	#name : 'VMTestMockInterpreter',
	#superclass : 'StackInterpreterSimulatorLSB',
	#instVars : [
		'interpreteBlock',
		'allocatedElements',
		'testPrimitiveBlock'
	],
	#category : 'VMMakerTests',
	#package : 'VMMakerTests'
}

{ #category : 'memory testing' }
VMTestMockInterpreter >> allocateParameters: anInteger using: allocationBlock [
	
	| allocated |
	allocated := super allocateParameters: anInteger using: allocationBlock.
	allocated ifNil: [ ^ nil ].
	
	allocatedElements add: allocated.
	^ allocated
]

{ #category : 'memory testing' }
VMTestMockInterpreter >> allocatedElements [
	
	^ allocatedElements 
]

{ #category : 'initialization' }
VMTestMockInterpreter >> basicInitialize [

	super basicInitialize.
	allocatedElements := Set new
]

{ #category : 'accessing' }
VMTestMockInterpreter >> enterSmalltalkExecutiveImplementation [
	"Run the test's interpreteBlock instead of the bytecodes, after what
	 StackInterpreter>>#enterSmalltalkExecutiveImplementation does before it interprets: the
	 setjmp for reentry (a longjmp to reenterInterpreter enters this again: see
	 StackInterpreter>>#enterSmalltalkExecutive), and the drop of the entries of the meta
	 primitives that a reentry abandons"

	self sigset: reenterInterpreter jmp: 0.
	self forgetMetaPrimitiveEntriesOfAbandonedActivations.
	interpreteBlock value
]

{ #category : 'initialization' }
VMTestMockInterpreter >> free: aPointer [

	allocatedElements remove: aPointer.
	^ super free: aPointer
]

{ #category : 'accessing' }
VMTestMockInterpreter >> interpreteBlock [
	^ interpreteBlock
]

{ #category : 'accessing' }
VMTestMockInterpreter >> interpreteBlock: anObject [
	interpreteBlock := anObject
]

{ #category : 'initialization' }
VMTestMockInterpreter >> malloc: aSize [

	^ allocatedElements add: (super malloc: aSize)
]

{ #category : 'primitives - tests' }
VMTestMockInterpreter >> primitiveEvaluateTestBlock [
	"A primitive for the tests: it evaluates the block of the test (which may fail it).
	 The tests put it in the primitive table, or name it in a named primitive's method."

	^ testPrimitiveBlock value
]

{ #category : 'primitives - tests' }
VMTestMockInterpreter >> testPrimitiveBlock: aBlock [

	testPrimitiveBlock := aBlock
]
