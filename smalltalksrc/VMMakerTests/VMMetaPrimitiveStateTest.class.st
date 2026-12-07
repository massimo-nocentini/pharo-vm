"
I test the state that the meta primitives primitiveDoPrimitiveWithArgs (118, tryPrimitive:withArgs:) and primitiveDoNamedPrimitiveWithArgs (218, tryNamedPrimitiveIn:for:withArgs:) restore when the primitive they run fails: their own arguments, whatever that primitive did (run 218, run 118, run the GC, call back into the image and run a meta primitive there).

The primitive they run is VMTestMockInterpreter>>#primitiveEvaluateTestBlock, at index 1 of the primitive table and as the named primitive of the method that newNamedPrimitiveMethod builds.
"
Class {
	#name : 'VMMetaPrimitiveStateTest',
	#superclass : 'VMAbstractFFITest',
	#instVars : [
		'tryPrimitiveMethod',
		'tryNamedPrimitiveMethod'
	],
	#category : 'VMMakerTests',
	#package : 'VMMakerTests'
}

{ #category : 'helpers' }
VMMetaPrimitiveStateTest >> callBackFromPrimitiveDuring: aBlock [
	"Enter the interpreter from a callback as a primitive does (ThreadedFFI's same-thread
	 runner or a plugin calling ptEnterInterpreterFromCallback), evaluate aBlock as the
	 callback's Smalltalk code, and return from the callback to the primitive"

	| callbackContext |
	callbackContext := VMCallbackContext new.
	callbackContext trampoline: ExitInterpreter new.
	interpreter interpreteBlock: [
		aBlock value.
		interpreter ptExitInterpreterToCallback: callbackContext ].
	[ interpreter ptEnterInterpreterFromCallback: callbackContext ]
		on: ExitInterpreter
		do: [ nil ]
]

{ #category : 'helpers' }
VMMetaPrimitiveStateTest >> newArrayOf: aCollection [

	| array |
	array := self newArrayWithSlots: aCollection size.
	aCollection withIndexDo: [ :each :index |
		memory storePointer: index - 1 ofObject: array withValue: each ].
	^ array
]

{ #category : 'helpers' }
VMMetaPrimitiveStateTest >> newNamedPrimitiveMethod [
	"A method of no argument whose primitive is the named primitive primitiveEvaluateTestBlock
	 of the VM itself (module nil): callPrimitive: 117, and a first literal #(nil name 0 0)"

	| spec |
	spec := self newArrayWithSlots: 4 classIndex: ClassArrayCompactIndex.
	memory storePointer: 0 ofObject: spec withValue: memory nilObject.
	memory storePointer: 1 ofObject: spec withValue: (#primitiveEvaluateTestBlock forMemory: memory inMethod: nil).
	memory storePointer: 2 ofObject: spec withValue: (memory integerObjectOf: 0).
	memory storePointer: 3 ofObject: spec withValue: (memory integerObjectOf: 0).
	^ methodBuilder
		newMethod;
		isPrimitive: true;
		numberOfArguments: 0;
		bytecodes: #[ 16rF8 16r75 16r00 ];
		literals: { spec. memory nilObject. memory nilObject };
		buildMethod
]

{ #category : 'helpers' }
VMMetaPrimitiveStateTest >> pushTryNamedPrimitive: aMethod receiver: receiver arguments: arguments [
	"Push receiver tryNamedPrimitiveIn: aMethod for: receiver withArgs: arguments, and answer arguments"

	interpreter push: receiver.
	interpreter push: aMethod.
	interpreter push: receiver.
	interpreter push: arguments.
	interpreter newMethod: tryNamedPrimitiveMethod.
	interpreter argumentCount: 3.
	^ arguments
]

{ #category : 'helpers' }
VMMetaPrimitiveStateTest >> pushTryPrimitive: primitiveIndex receiver: receiver arguments: arguments [
	"Push receiver tryPrimitive: primitiveIndex withArgs: arguments, and answer arguments"

	interpreter push: receiver.
	interpreter push: (memory integerObjectOf: primitiveIndex).
	interpreter push: arguments.
	interpreter newMethod: tryPrimitiveMethod.
	interpreter argumentCount: 2.
	^ arguments
]

{ #category : 'running' }
VMMetaPrimitiveStateTest >> setUp [

	super setUp.

	"the named primitives of the VM itself (module nil) are those of this mock code generator"
	interpreter primitiveTable at: 1 + 1 put: #primitiveEvaluateTestBlock.
	interpreter codeGeneratorToComputeAccessorDepth: (VMMockCodeGenerator for: interpreter).
	interpreter codeGeneratorToComputeAccessorDepth initializeWithPrimitiveTable.
	interpreter initializePluginEntries.

	"an Array class for eeInstantiateClassIndex: (218 kept its state in a new Array before metaPrimitiveRoots)"
	self setArrayClassIntoClassTable.

	"callPrimitive: 118 and callPrimitive: 218"
	tryPrimitiveMethod := methodBuilder
		newMethod;
		isPrimitive: true;
		numberOfArguments: 2;
		bytecodes: #[ 16rF8 16r76 16r00 ];
		buildMethod.
	tryNamedPrimitiveMethod := methodBuilder
		newMethod;
		isPrimitive: true;
		numberOfArguments: 3;
		bytecodes: #[ 16rF8 16rDA 16r00 ];
		buildMethod
]

{ #category : 'running' }
VMMetaPrimitiveStateTest >> setArrayClassIntoClassTable [

	| aClass |
	aClass := self newClassInOldSpaceWithSlots: 0 instSpec: Array instSpec.
	memory setHashBitsOf: aClass to: ClassArrayCompactIndex.
	memory
		storePointer: ClassArrayCompactIndex
		ofObject: memory classTableFirstPage
		withValue: aClass
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testEntriesOfActivationsThatNeverReturnedAtTheSameStackPointerAreDropped [
	"As testEntriesOfActivationsThatNeverReturnedAreDropped, but each abandoned activation ran
	 its primitive with two arguments, so that the next activation starts at the stack pointer
	 at which the abandoned one called its primitive, with two arguments (a check of the stack
	 pointer and of the argument count alone would take the entry for that of its caller)."

	| receiver tryArguments |
	receiver := memory integerObjectOf: 17.
	interpreter testPrimitiveBlock: [ Error signal: 'leaves 118 for good' ].
	40 timesRepeat: [
		[ self pushTryPrimitive: 1 receiver: receiver arguments: (self newArrayOf: { memory integerObjectOf: 3. memory integerObjectOf: 4 }).
		  interpreter primitiveDoPrimitiveWithArgs ] on: Error do: [ :e | e return: nil ].
		"the receiver and the two arguments that the abandoned activation left on the stack"
		interpreter pop: 3 ].
	self assert: (interpreter instVarNamed: 'metaPrimitiveDepth') <= 16.

	interpreter testPrimitiveBlock: [ interpreter primitiveFail ].
	tryArguments := self pushTryPrimitive: 1 receiver: receiver arguments: (self newArrayWithSlots: 0).
	interpreter primitiveDoPrimitiveWithArgs.

	self assert: interpreter primFailCode equals: PrimErrGenericFailure.
	self assert: interpreter popStack equals: tryArguments.
	self assert: interpreter popStack equals: (memory integerObjectOf: 1).
	self assert: interpreter popStack equals: receiver
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testFailingNamedPrimitiveInACallbackOfTryPrimitiveGivesEachFallbackItsOwnArguments [
	"17 tryPrimitive: 1 withArgs: #(), where primitive 1 calls back into the image; the callback
	 runs a failing named primitive with 218, collects garbage, and returns; then primitive 1
	 fails.  Each fallback sees its own arguments (218's is not taken for 118's), the young
	 argument array of 118 moved by the scavenge."

	| receiver canary holder namedArguments named218Arguments innerStack |
	receiver := memory integerObjectOf: 17.
	canary := memory integerObjectOf: 16rAF3BAB3.
	holder := self newOldSpaceObjectWithSlots: 1.
	interpreter push: canary.
	memory storePointer: 0 ofObject: holder withValue: (self pushTryPrimitive: 1 receiver: receiver arguments: (self newArrayWithSlots: 0)).

	interpreter testPrimitiveBlock: [
		self callBackFromPrimitiveDuring: [
			interpreter testPrimitiveBlock: [ interpreter primitiveFail ].
			namedArguments := self newArrayWithSlots: 0.
			named218Arguments := self pushTryNamedPrimitive: self newNamedPrimitiveMethod receiver: receiver arguments: namedArguments.
			interpreter primitiveDoNamedPrimitiveWithArgs.
			self assert: interpreter failed.
			innerStack := (1 to: 4) collect: [ :i | interpreter popStack ].
			self assert: innerStack first equals: named218Arguments.
			interpreter initPrimCall.
			memory doScavenge: 1 "TenureByAge" ].
		interpreter primitiveFail ].
	interpreter primitiveDoPrimitiveWithArgs.

	self assert: interpreter failed.
	self assert: interpreter argumentCount equals: 2.
	self assert: interpreter popStack equals: (memory fetchPointer: 0 ofObject: holder).
	self assert: interpreter popStack equals: (memory integerObjectOf: 1).
	self assert: interpreter popStack equals: receiver.
	self assert: interpreter popStack equals: canary
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testNamedPrimitiveFailingAfterAScavengeGetsItsOwnMovedArguments [
	"17 tryNamedPrimitiveIn: aMethod for: 17 withArgs: #(), where the named primitive collects
	 garbage and fails: the fallback sees the method and the argument array where they are now."

	| receiver holder namedMethod |
	receiver := memory integerObjectOf: 17.
	namedMethod := self newNamedPrimitiveMethod.
	holder := self newOldSpaceObjectWithSlots: 1.
	memory storePointer: 0 ofObject: holder withValue: (self pushTryNamedPrimitive: namedMethod receiver: receiver arguments: (self newArrayWithSlots: 0)).
	interpreter testPrimitiveBlock: [
		memory doScavenge: 1 "TenureByAge".
		interpreter primitiveFail ].

	interpreter primitiveDoNamedPrimitiveWithArgs.

	self assert: interpreter failed.
	self assert: interpreter argumentCount equals: 3.
	self assert: interpreter popStack equals: (memory fetchPointer: 0 ofObject: holder).
	self assert: interpreter popStack equals: receiver.
	self assert: interpreter popStack equals: namedMethod.
	self assert: interpreter popStack equals: receiver
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testTryPrimitiveRunningAFailingNamedPrimitiveSeesItsOwnArray [
	"118 runs a failing 218: the fallback sees its own array.
	 17 tryPrimitive: 218 withArgs: { aMethod. 17. #() }, where the named primitive of aMethod fails:
	 218 fails, then 118 fails, and the fallback of tryPrimitive:withArgs: gets its own arguments,
	 not the state of 218."

	| receiver canary tryArguments |
	receiver := memory integerObjectOf: 17.
	canary := memory integerObjectOf: 16rAF3BAB3.
	interpreter testPrimitiveBlock: [ interpreter primitiveFail ].
	interpreter push: canary.
	tryArguments := self
		pushTryPrimitive: 218
		receiver: receiver
		arguments: (self newArrayOf: { self newNamedPrimitiveMethod. receiver. self newArrayWithSlots: 0 }).

	interpreter primitiveDoPrimitiveWithArgs.

	self assert: interpreter failed.
	self assert: interpreter argumentCount equals: 2.
	self assert: interpreter popStack equals: tryArguments.
	self assert: interpreter popStack equals: (memory integerObjectOf: 218).
	self assert: interpreter popStack equals: receiver.
	self assert: interpreter popStack equals: canary
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testTryPrimitiveRunningTryPrimitiveThatScavengesAndFailsGivesEachFallbackItsOwnArguments [
	"17 tryPrimitive: 118 withArgs: { 1. #() }, where primitive 1 collects garbage and fails: the inner
	 118 fails, then the outer, whose fallback gets its own argument array, where the scavenge moved it."

	| receiver canary holder innerArguments |
	receiver := memory integerObjectOf: 17.
	canary := memory integerObjectOf: 16rAF3BAB3.
	holder := self newOldSpaceObjectWithSlots: 1.
	interpreter push: canary.
	innerArguments := self newArrayOf: { memory integerObjectOf: 1. self newArrayWithSlots: 0 }.
	memory storePointer: 0 ofObject: holder withValue: (self pushTryPrimitive: 118 receiver: receiver arguments: innerArguments).
	interpreter testPrimitiveBlock: [
		memory doScavenge: 1 "TenureByAge".
		interpreter primitiveFail ].

	interpreter primitiveDoPrimitiveWithArgs.

	self assert: interpreter failed.
	self assert: interpreter argumentCount equals: 2.
	self assert: interpreter popStack equals: (memory fetchPointer: 0 ofObject: holder).
	self assert: interpreter popStack equals: (memory integerObjectOf: 118).
	self assert: interpreter popStack equals: receiver.
	self assert: interpreter popStack equals: canary
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testEntriesOfActivationsThatNeverReturnedAreDropped [
	"In the Cog VM, a primitive run by 118 that switches processes or activates a method leaves the
	 C frame of 118 for good (here: the primitive signals an exception).  The next activations
	 drop the entries such activations leave behind (at the latest when no entry is free): 40 of
	 them do not exhaust the MetaPrimitiveMaxDepth entries, and the last 118 still restores its
	 own arguments."

	| receiver tryArguments |
	receiver := memory integerObjectOf: 17.
	interpreter testPrimitiveBlock: [ Error signal: 'leaves 118 for good' ].
	40 timesRepeat: [
		[ self pushTryPrimitive: 1 receiver: receiver arguments: (self newArrayWithSlots: 0).
		  interpreter primitiveDoPrimitiveWithArgs ] on: Error do: [ :e | e return: nil ].
		"the receiver that the abandoned activation left on the stack"
		interpreter pop: 1 ].
	self assert: (interpreter instVarNamed: 'metaPrimitiveDepth') <= 16.

	interpreter testPrimitiveBlock: [ interpreter primitiveFail ].
	tryArguments := self pushTryPrimitive: 1 receiver: receiver arguments: (self newArrayWithSlots: 0).
	interpreter primitiveDoPrimitiveWithArgs.

	self assert: interpreter failed.
	self assert: interpreter primFailCode equals: PrimErrGenericFailure.
	self assert: interpreter popStack equals: tryArguments.
	self assert: interpreter popStack equals: (memory integerObjectOf: 1).
	self assert: interpreter popStack equals: receiver
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testMetaPrimitivesNestedTooDeeplyFailWithLimitExceeded [
	"17 tryPrimitive: 118 withArgs: { 118. { ... { 1. #() } } }: 16 activations of 118 nested
	 directly run primitive 1 (MetaPrimitiveMaxDepth); a 17th fails with PrimErrLimitExceeded
	 negated, and the outermost restores its own arguments."

	| receiver tryArguments |
	receiver := memory integerObjectOf: 17.
	interpreter testPrimitiveBlock: [ interpreter pop: 1 thenPush: (memory integerObjectOf: 42) ].
	#( 16 17 ) do: [ :depth | | arguments |
		arguments := self newArrayOf: { memory integerObjectOf: 1. self newArrayWithSlots: 0 }.
		"the activation pushed below runs 118 with arguments, and so on: depth activations in all"
		depth - 2 timesRepeat: [ arguments := self newArrayOf: { memory integerObjectOf: 118. arguments } ].
		tryArguments := self pushTryPrimitive: 118 receiver: receiver arguments: arguments.
		interpreter primitiveDoPrimitiveWithArgs.
		depth = 16
			ifTrue: [
				self deny: interpreter failed.
				self assert: interpreter popStack equals: (memory integerObjectOf: 42) ]
			ifFalse: [
				self assert: interpreter primFailCode equals: PrimErrLimitExceeded negated.
				self assert: interpreter popStack equals: tryArguments.
				self assert: interpreter popStack equals: (memory integerObjectOf: 118).
				self assert: interpreter popStack equals: receiver ].
		self assert: (interpreter instVarNamed: 'metaPrimitiveDepth') equals: 0.
		interpreter initPrimCall ]
]
