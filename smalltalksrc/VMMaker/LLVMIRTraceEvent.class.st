"
Single recorded intrinsic invocation inside LLVMIRBytecodeSimulator, used to
verify Design Invariant 3 (zero mutation before cold fallback), flush ordering,
and C-vs-simulator trace parity.
"
Class {
	#name : 'LLVMIRTraceEvent',
	#superclass : 'Object',
	#instVars : [
		'name',
		'arguments',
		'result'
	],
	#category : 'VMMaker-LLVMIR-Simulation',
	#package : 'VMMaker',
	#tag : 'LLVMIR-Simulation'
}

{ #category : 'instance creation' }
LLVMIRTraceEvent class >> name: aString arguments: anArray result: anObject [

	^ self new
		name: aString;
		arguments: anArray;
		result: anObject;
		yourself
]

{ #category : 'accessing' }
LLVMIRTraceEvent >> arguments [

	^ arguments
]

{ #category : 'accessing' }
LLVMIRTraceEvent >> arguments: anArray [

	arguments := anArray
]

{ #category : 'accessing' }
LLVMIRTraceEvent >> name [

	^ name
]

{ #category : 'accessing' }
LLVMIRTraceEvent >> name: aString [

	name := aString
]

{ #category : 'printing' }
LLVMIRTraceEvent >> printOn: aStream [

	aStream
		nextPutAll: name;
		nextPut: $(.
	arguments
		do: [ :a | a printOn: aStream ]
		separatedBy: [ aStream nextPutAll: ', ' ].
	aStream nextPut: $).
	result ifNotNil: [
		aStream nextPutAll: ' -> '.
		result printOn: aStream ]
]

{ #category : 'accessing' }
LLVMIRTraceEvent >> result [

	^ result
]

{ #category : 'accessing' }
LLVMIRTraceEvent >> result: anObject [

	result := anObject
]
