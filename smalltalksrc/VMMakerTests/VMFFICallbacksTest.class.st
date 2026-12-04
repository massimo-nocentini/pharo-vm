Class {
	#name : 'VMFFICallbacksTest',
	#superclass : 'VMAbstractFFITest',
	#category : 'VMMakerTests',
	#package : 'VMMakerTests'
}

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> doCallout: tfExternalFunction with: parametersArray [
	
	interpreter push: memory nilObject.
	interpreter push: tfExternalFunction.
	interpreter push: parametersArray. 
	
	interpreter argumentCount: 2.
	interpreter primitiveSameThreadCallout.

]

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> testPrimitiveSameThreadCallbackInCalloutSuspendsActiveProcess [

	| parametersArray tfExternalFunction oldActiveProcess callbackContext |

	callbackContext	:= VMCallbackContext new.

	tfExternalFunction := self createReturnFloatExternalFunctionFor: [ 
		interpreter ptEnterInterpreterFromCallback: callbackContext ].
	
	oldActiveProcess := interpreter activeProcess.

	parametersArray := self newArrayWithSlots: 0.

	interpreter push: memory nilObject.
	interpreter push: tfExternalFunction.
	interpreter push: parametersArray. 

	interpreter interpreteBlock: [ | oldActiveProcessContext |
		"The test will enter the callout primitive, call this callback, assert and then finish.
		We do not return from the callback in this test"
		
		"Assert that at callback time:
		 - the process doing the callout is suspended (has a valid instruction pointer)
		 - not stored in the ready list
		 - not stored as active process"
		oldActiveProcessContext := memory fetchPointer: SuspendedContextIndex ofObject: oldActiveProcess.
		self assert: (interpreter isLiveContext: oldActiveProcessContext).
		self deny: (self readyProcesses includes: oldActiveProcess).
		^ self deny: interpreter activeProcess equals: oldActiveProcess ].
	
	interpreter argumentCount: 2.
	interpreter primitiveSameThreadCallout.
]

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> testPrimitiveSameThreadCallbackReturnKeepsAllOtherProcessesInReady [

	| parametersArray tfExternalFunction callbackContext processBefore |

	callbackContext	:= VMCallbackContext new.
	callbackContext trampoline: ExitInterpreter new.

	processBefore := self readyProcesses.

	tfExternalFunction := self createReturnFloatExternalFunctionFor: [ 
		[interpreter ptEnterInterpreterFromCallback: callbackContext] on: ExitInterpreter do: [ 3.14 ] ].
	
	parametersArray := self newArrayWithSlots: 0.

	interpreter push: memory nilObject.
	interpreter push: tfExternalFunction.
	interpreter push: parametersArray. 

	interpreter interpreteBlock: [ interpreter ptExitInterpreterToCallback: callbackContext ].
	interpreter argumentCount: 2.
	interpreter primitiveSameThreadCallout.
	
	self assertCollection: self readyProcesses hasSameElements: processBefore
]

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> testPrimitiveSameThreadCallbackReturnResumesCalloutProcess [

	| parametersArray tfExternalFunction oldActiveProcess callbackContext |

	callbackContext	:= VMCallbackContext new.
	callbackContext trampoline: ExitInterpreter new.

	tfExternalFunction := self createReturnFloatExternalFunctionFor: [ 
		[interpreter ptEnterInterpreterFromCallback: callbackContext] 
			on: ExitInterpreter do: [ 3.14 ] ].
	
	oldActiveProcess := interpreter activeProcess.

	parametersArray := self newArrayWithSlots: 0.

	interpreter push: memory nilObject.
	interpreter push: tfExternalFunction.
	interpreter push: parametersArray. 

	interpreter interpreteBlock: [ interpreter ptExitInterpreterToCallback: callbackContext ].
	interpreter argumentCount: 2.
	interpreter primitiveSameThreadCallout.
	
	self assert: interpreter activeProcess equals: oldActiveProcess.
]

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> testPrimitiveSameThreadReentrantCallbackRestoresCalloutProcess [

	| parametersArray tfExternalFunction oldActiveProcess callbackContext numberOfCallbacks innerCallbackContext tfExternalFunction2 |

	callbackContext	:= VMCallbackContext new.
	callbackContext trampoline: ExitInterpreter new.

	numberOfCallbacks := 0.

	innerCallbackContext	:= VMCallbackContext new.
	innerCallbackContext trampoline: ExitInterpreter new.

	tfExternalFunction := self createReturnFloatExternalFunctionFor: [ 
		[interpreter ptEnterInterpreterFromCallback: callbackContext] 
			on: ExitInterpreter do: [ 3.14 ] ].

	tfExternalFunction2 := self createReturnFloatExternalFunctionFor: [ 
		[interpreter ptEnterInterpreterFromCallback: innerCallbackContext] 
			on: ExitInterpreter do: [ 3.14 ] ].
	
	oldActiveProcess := interpreter activeProcess.

	parametersArray := self newArrayWithSlots: 0.

	interpreter interpreteBlock: [ 
		numberOfCallbacks := numberOfCallbacks + 1.
		numberOfCallbacks = 1 ifTrue: [  
				self doCallout: tfExternalFunction2 with: parametersArray ].
			
		interpreter ptExitInterpreterToCallback: callbackContext ].

	self doCallout: tfExternalFunction with: parametersArray.
	
	self assert: interpreter activeProcess equals: oldActiveProcess.
]

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> callBackFromPrimitiveDuring: aBlock [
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

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> testCallbackReturnRestoresThePrimitiveFailureStateOfThePrimitive [

	| primitiveMethod primFailCodeInCallback |
	primitiveMethod := self newMethodWithBytecodes: #[ 1 2 3 4 5 6 7 8 ].
	interpreter newMethod: primitiveMethod.
	interpreter instVarNamed: 'primitiveFunctionPointer' put: #primitiveExternalCall.
	interpreter instVarNamed: 'metaAccessorDepth' put: 2.
	interpreter push: memory nilObject.
	interpreter argumentCount: 0.
	interpreter primFailCode: PrimErrBadArgument.

	self callBackFromPrimitiveDuring: [
		primFailCodeInCallback := interpreter primFailCode.
		"what the sends and primitives of the callback leave behind"
		interpreter newMethod: memory nilObject.
		interpreter instVarNamed: 'primitiveFunctionPointer' put: #primitiveAdd.
		interpreter instVarNamed: 'metaAccessorDepth' put: -2.
		interpreter primFailCode: 0 ].

	self assert: primFailCodeInCallback equals: 0.
	self assert: interpreter primFailCode equals: PrimErrBadArgument.
	self assert: interpreter newMethod equals: primitiveMethod.
	self assert: interpreter primitiveFunctionPointer equals: #primitiveExternalCall.
	self assert: (interpreter instVarNamed: 'metaAccessorDepth') equals: 2
]

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> testMethodReturnAfterCallbackPopsTheArgumentsOfThePrimitive [
	"A primitive with two arguments calls back; the callback's last send has none.
	 methodReturnInteger: must pop the receiver and the two arguments of the primitive."

	| stackPointerBefore |
	interpreter newMethod: (self newMethodWithBytecodes: #[ 1 2 3 4 5 6 7 8 ]).
	interpreter push: memory nilObject.
	interpreter push: (memory integerObjectOf: 1).
	interpreter push: (memory integerObjectOf: 2).
	interpreter argumentCount: 2.
	stackPointerBefore := interpreter stackPointer.

	self callBackFromPrimitiveDuring: [ interpreter argumentCount: 0 ].

	self assert: interpreter argumentCount equals: 2.
	self assert: interpreter stackPointer equals: stackPointerBefore.
	interpreter methodReturnInteger: 42.
	self assert: interpreter stackTop equals: (memory integerObjectOf: 42).
	self assert: interpreter stackPointer equals: stackPointerBefore + (2 * memory wordSize)
]

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> testPrimitiveSameThreadCallbackReturnRestoresArgumentCount [

	| parametersArray tfExternalFunction callbackContext |

	callbackContext	:= VMCallbackContext new.
	callbackContext trampoline: ExitInterpreter new.

	tfExternalFunction := self createReturnFloatExternalFunctionFor: [ 
		[interpreter ptEnterInterpreterFromCallback: callbackContext] 
			on: ExitInterpreter do: [ 3.14 ] ].

	parametersArray := self newArrayWithSlots: 0.

	interpreter push: memory nilObject.
	interpreter push: tfExternalFunction.
	interpreter push: parametersArray. 

	interpreter interpreteBlock: [
		"the callback's code sends a message of 7 arguments"
		interpreter argumentCount: 7.
		interpreter ptExitInterpreterToCallback: callbackContext ].
	interpreter argumentCount: 2.
	interpreter primitiveSameThreadCallout.

	self assert: interpreter argumentCount equals: 2
]

{ #category : 'tests - callbacks' }
VMFFICallbacksTest >> testNestedCallbacksRestoreTheStateOfEachPrimitive [
	"A primitive with two arguments calls back; a primitive of the callback with one argument
	 that has failed already calls back again.  Each return gives each primitive its own state."

	| innerArgumentCount innerPrimFailCode |
	interpreter newMethod: (self newMethodWithBytecodes: #[ 1 2 3 4 5 6 7 8 ]).
	interpreter push: memory nilObject.
	interpreter argumentCount: 2.

	self callBackFromPrimitiveDuring: [
		interpreter argumentCount: 1.
		interpreter primFailCode: PrimErrBadArgument.
		self callBackFromPrimitiveDuring: [
			interpreter argumentCount: 0.
			interpreter primFailCode: 0 ].
		innerArgumentCount := interpreter argumentCount.
		innerPrimFailCode := interpreter primFailCode.
		interpreter argumentCount: 7.
		interpreter primFailCode: 0 ].

	self assert: innerArgumentCount equals: 1.
	self assert: innerPrimFailCode equals: PrimErrBadArgument.
	self assert: interpreter argumentCount equals: 2.
	self assert: interpreter primFailCode equals: 0.
	self assert: (interpreter instVarNamed: 'callbackPrimitiveStates') isNil
]
