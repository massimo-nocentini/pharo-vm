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
VMMetaPrimitiveStateTest >> abandonTryPrimitiveRunning: aBlock [
	"Push and run receiver tryPrimitive: 1 withArgs: anArray, where anArray is what aBlock answers,
	 and primitive 1 leaves 118 for good as a primitive that switches processes or activates a
	 method does in the Cog VM: it replaces the receiver and arguments on the stack and enters
	 the innermost executive again (a longjmp to reenterInterpreter).  The executive, entered
	 again, evaluates the test's interpreteBlock from its start."

	interpreter testPrimitiveBlock: [
		interpreter pop: interpreter argumentCount + 1 thenPush: memory nilObject.
		(interpreter instVarNamed: 'reenterInterpreter')
			returnValue: self returnToInterpreter;
			signal ].
	self pushTryPrimitive: 1 receiver: (memory integerObjectOf: 17) arguments: aBlock value.
	interpreter primitiveDoPrimitiveWithArgs.
	self fail: 'primitive 1 returned to 118'
]

{ #category : 'helpers' }
VMMetaPrimitiveStateTest >> metaPrimitiveDepth [

	^ interpreter instVarNamed: 'metaPrimitiveDepth'
]

{ #category : 'helpers' }
VMMetaPrimitiveStateTest >> metaPrimitiveMaxDepth [

	^ StackInterpreter classPool at: #MetaPrimitiveMaxDepth
]

{ #category : 'helpers' }
VMMetaPrimitiveStateTest >> returnToInterpreter [

	^ StackInterpreter classPool at: #ReturnToInterpreter
]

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
VMMetaPrimitiveStateTest >> testAnActivationWithNoRoomLeftDoesNotDropTheEntriesBelowIt [
	"MetaPrimitiveMaxDepth - 1 activations of 118 left their entries (their primitive never
	 returned, and the executive has not been entered again yet).  Then 17 tryPrimitive: 1
	 withArgs: #(), whose primitive runs 118 again (as a perform: run by 118 that activates a
	 method running 118, in the interpreter), then collects garbage and fails.  The inner 118
	 has no room for its entry: it fails without dropping any entry (the live one of the outer
	 118 among them), and the outer restores its own argument array, where the scavenge left
	 it; the entries below are still traced.  (pharo-12-fixes 88264b094 dropped every entry
	 there, the outer's too, so the outer restored a stale array and brought the dropped entries
	 back as stale roots: SIGSEGV in the next full GC.)"

	| receiver canary holder inInner innerFailCode |
	receiver := memory integerObjectOf: 17.
	interpreter testPrimitiveBlock: [ Error signal: 'leaves 118 for good' ].
	self metaPrimitiveMaxDepth - 1 timesRepeat: [
		[ self pushTryPrimitive: 1 receiver: receiver arguments: (self newArrayOf: { memory integerObjectOf: 3 }).
		  interpreter primitiveDoPrimitiveWithArgs ] on: Error do: [ :e | e return: nil ].
		"the receiver and the argument that the abandoned activation left on the stack"
		interpreter pop: 2 ].
	self assert: self metaPrimitiveDepth equals: self metaPrimitiveMaxDepth - 1.

	canary := memory integerObjectOf: 16rAF3BAB3.
	holder := self newOldSpaceObjectWithSlots: 1.
	inInner := false.
	interpreter testPrimitiveBlock: [
		inInner
			ifTrue: [ interpreter primitiveFail ]
			ifFalse: [
				inInner := true.
				self pushTryPrimitive: 1 receiver: receiver arguments: (self newArrayWithSlots: 0).
				interpreter primitiveDoPrimitiveWithArgs.
				innerFailCode := interpreter primFailCode.
				interpreter pop: 3.
				interpreter initPrimCall.
				memory doScavenge: 1 "TenureByAge".
				interpreter primitiveFail ] ].
	interpreter push: canary.
	memory storePointer: 0 ofObject: holder withValue: (self pushTryPrimitive: 1 receiver: receiver arguments: (self newArrayWithSlots: 0)).

	interpreter primitiveDoPrimitiveWithArgs.

	self assert: innerFailCode equals: PrimErrLimitExceeded negated.
	self assert: interpreter failed.
	self assert: self metaPrimitiveDepth equals: self metaPrimitiveMaxDepth - 1.
	self assert: interpreter popStack equals: (memory fetchPointer: 0 ofObject: holder).
	self assert: interpreter popStack equals: (memory integerObjectOf: 1).
	self assert: interpreter popStack equals: receiver.
	self assert: interpreter popStack equals: canary.
	"the entries left below are still GC roots, and the GC updated them"
	0 to: self metaPrimitiveMaxDepth - 2 do: [ :entry | | array |
		array := (interpreter instVarNamed: 'metaPrimitiveRoots') at: entry * 2.
		self deny: (memory isOopForwarded: array).
		self assert: (memory isArray: array).
		self assert: (memory numSlotsOf: array) equals: 1.
		self assert: (memory fetchPointer: 0 ofObject: array) equals: (memory integerObjectOf: 3) ]
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testEntriesOfActivationsAbandonedByAReentryOfTheExecutiveAreDropped [
	"17 tryPrimitive: 1 withArgs: #(), where primitive 1 calls back into the image.  In the
	 callback, 40 activations of 118 run a primitive that leaves 118 for good
	 (abandonTryPrimitiveRunning:), each with { 3. shared }: the executive of the callback,
	 entered again, drops their entries and only theirs (the outer 118's is below the callback's
	 floor).  Then, in the callback, 118 with shared as its argument array (the last element of
	 the abandoned ones) and 118 running 118 run, and their fallbacks see their own arrays; and
	 MetaPrimitiveMaxDepth - 1 activations nested directly fit above the outer's entry, one more
	 does not.  Then primitive 1 fails, and the outer restores its own arguments."

	| receiver canary holder shared abandoned arguments tryArguments innerArguments |
	receiver := memory integerObjectOf: 17.
	canary := memory integerObjectOf: 16rAF3BAB3.
	holder := self newOldSpaceObjectWithSlots: 1.
	shared := self newArrayWithSlots: 0.
	interpreter push: canary.
	memory storePointer: 0 ofObject: holder withValue: (self pushTryPrimitive: 1 receiver: receiver arguments: (self newArrayWithSlots: 0)).
	abandoned := 0.

	interpreter testPrimitiveBlock: [
		self callBackFromPrimitiveDuring: [
			self assert: self metaPrimitiveDepth equals: 1.
			abandoned < 40 ifTrue: [
				abandoned := abandoned + 1.
				self abandonTryPrimitiveRunning: [ self newArrayOf: { memory integerObjectOf: 3. shared } ] ].
			interpreter pop: 40 "what the abandoned activations left on the stack".

			"flat: 17 tryPrimitive: 1 withArgs: shared"
			interpreter testPrimitiveBlock: [ interpreter primitiveFail ].
			tryArguments := self pushTryPrimitive: 1 receiver: receiver arguments: shared.
			interpreter primitiveDoPrimitiveWithArgs.
			self assert: interpreter failed.
			self assert: interpreter primFailCode equals: PrimErrGenericFailure.
			self assert: interpreter popStack equals: tryArguments.
			self assert: interpreter popStack equals: (memory integerObjectOf: 1).
			self assert: interpreter popStack equals: receiver.
			interpreter initPrimCall.

			"nested: 17 tryPrimitive: 118 withArgs: { 1. #() }"
			innerArguments := self newArrayOf: { memory integerObjectOf: 1. self newArrayWithSlots: 0 }.
			tryArguments := self pushTryPrimitive: 118 receiver: receiver arguments: innerArguments.
			interpreter primitiveDoPrimitiveWithArgs.
			self assert: interpreter failed.
			self assert: interpreter popStack equals: tryArguments.
			self assert: interpreter popStack equals: (memory integerObjectOf: 118).
			self assert: interpreter popStack equals: receiver.
			interpreter initPrimCall.

			"MetaPrimitiveMaxDepth - 1 and MetaPrimitiveMaxDepth activations nested directly"
			interpreter testPrimitiveBlock: [ interpreter pop: 1 thenPush: (memory integerObjectOf: 42) ].
			{ self metaPrimitiveMaxDepth - 1. self metaPrimitiveMaxDepth } do: [ :depth |
				arguments := self newArrayOf: { memory integerObjectOf: 1. self newArrayWithSlots: 0 }.
				depth - 2 timesRepeat: [ arguments := self newArrayOf: { memory integerObjectOf: 118. arguments } ].
				tryArguments := self pushTryPrimitive: 118 receiver: receiver arguments: arguments.
				interpreter primitiveDoPrimitiveWithArgs.
				depth < self metaPrimitiveMaxDepth
					ifTrue: [
						self deny: interpreter failed.
						self assert: interpreter popStack equals: (memory integerObjectOf: 42) ]
					ifFalse: [
						self assert: interpreter primFailCode equals: PrimErrLimitExceeded negated.
						self assert: interpreter popStack equals: tryArguments.
						self assert: interpreter popStack equals: (memory integerObjectOf: 118).
						self assert: interpreter popStack equals: receiver ].
				self assert: self metaPrimitiveDepth equals: 1.
				interpreter initPrimCall ] ].
		interpreter primitiveFail ].
	interpreter primitiveDoPrimitiveWithArgs.

	self assert: abandoned equals: 40.
	self assert: interpreter failed.
	self assert: self metaPrimitiveDepth equals: 0.
	self assert: interpreter argumentCount equals: 2.
	self assert: interpreter popStack equals: (memory fetchPointer: 0 ofObject: holder).
	self assert: interpreter popStack equals: (memory integerObjectOf: 1).
	self assert: interpreter popStack equals: receiver.
	self assert: interpreter popStack equals: canary
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testMetaPrimitivesNestedTooDeeplyFailWithLimitExceeded [
	"17 tryPrimitive: 118 withArgs: { 118. { ... { 1. #() } } }: MetaPrimitiveMaxDepth activations
	 of 118 nested directly run primitive 1; one more fails with PrimErrLimitExceeded negated, and
	 the outermost restores its own arguments."

	| receiver tryArguments |
	receiver := memory integerObjectOf: 17.
	interpreter testPrimitiveBlock: [ interpreter pop: 1 thenPush: (memory integerObjectOf: 42) ].
	{ self metaPrimitiveMaxDepth. self metaPrimitiveMaxDepth + 1 } do: [ :depth | | arguments |
		arguments := self newArrayOf: { memory integerObjectOf: 1. self newArrayWithSlots: 0 }.
		"the activation pushed below runs 118 with arguments, and so on: depth activations in all"
		depth - 2 timesRepeat: [ arguments := self newArrayOf: { memory integerObjectOf: 118. arguments } ].
		tryArguments := self pushTryPrimitive: 118 receiver: receiver arguments: arguments.
		interpreter primitiveDoPrimitiveWithArgs.
		depth = self metaPrimitiveMaxDepth
			ifTrue: [
				self deny: interpreter failed.
				self assert: interpreter popStack equals: (memory integerObjectOf: 42) ]
			ifFalse: [
				self assert: interpreter primFailCode equals: PrimErrLimitExceeded negated.
				self assert: interpreter popStack equals: tryArguments.
				self assert: interpreter popStack equals: (memory integerObjectOf: 118).
				self assert: interpreter popStack equals: receiver ].
		self assert: self metaPrimitiveDepth equals: 0.
		interpreter initPrimCall ]
]

{ #category : 'tests' }
VMMetaPrimitiveStateTest >> testSixteenNamedPrimitivesCanNest [
	"Each activation of 218 takes two entries.  16 activations of 218 nested (the named primitive
	 runs 218 again, as a named primitive that calls back and a callback that runs 218 do, but
	 without the callbacks) take 32 entries, and all of them run"

	| receiver depthReached nest |
	receiver := memory integerObjectOf: 17.
	depthReached := 0.
	nest := nil.
	nest := [ :level |
		depthReached := level.
		level < 16 ifTrue: [
			self pushTryNamedPrimitive: self newNamedPrimitiveMethod receiver: receiver arguments: (self newArrayWithSlots: 0).
			interpreter testPrimitiveBlock: [ nest value: level + 1 ].
			interpreter primitiveDoNamedPrimitiveWithArgs.
			self deny: interpreter failed.
			self assert: interpreter popStack equals: (memory integerObjectOf: level + 1) ].
		interpreter pop: 1 thenPush: (memory integerObjectOf: level) ].
	self pushTryNamedPrimitive: self newNamedPrimitiveMethod receiver: receiver arguments: (self newArrayWithSlots: 0).
	interpreter testPrimitiveBlock: [ nest value: 1 ].
	interpreter primitiveDoNamedPrimitiveWithArgs.

	self deny: interpreter failed.
	self assert: depthReached equals: 16.
	self assert: interpreter popStack equals: (memory integerObjectOf: 1).
	self assert: self metaPrimitiveDepth equals: 0
]
