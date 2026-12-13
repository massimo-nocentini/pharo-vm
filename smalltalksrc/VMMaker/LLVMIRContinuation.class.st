"
Terminating continuation value returned by every LLVMIRBytecodes handler when
executed inside LLVMIRBytecodeSimulator.
"
Class {
	#name : 'LLVMIRContinuation',
	#superclass : 'Object',
	#instVars : [
		'kind',
		'arguments'
	],
	#category : 'VMMaker-LLVMIR-Simulation',
	#package : 'VMMaker',
	#tag : 'LLVMIR-Simulation'
}

{ #category : 'instance creation' }
LLVMIRContinuation class >> kind: aSymbol [

	^ self kind: aSymbol arguments: #()
]

{ #category : 'instance creation' }
LLVMIRContinuation class >> kind: aSymbol arguments: anArray [

	^ self new
		kind: aSymbol;
		arguments: anArray;
		yourself
]

{ #category : 'comparing' }
LLVMIRContinuation >> = other [

	self class == other class ifFalse: [ ^ false ].
	kind = other kind ifFalse: [ ^ false ].
	arguments size = other arguments size ifFalse: [ ^ false ].
	1 to: arguments size do: [ :i |
		| a b |
		a := arguments at: i.
		b := other arguments at: i.
		(a isFloat and: [ b isFloat and: [ a isNaN and: [ b isNaN ] ] ])
			ifFalse: [ a = b ifFalse: [ ^ false ] ] ].
	^ true
]

{ #category : 'accessing' }
LLVMIRContinuation >> arguments [

	^ arguments
]

{ #category : 'accessing' }
LLVMIRContinuation >> arguments: anArray [

	arguments := anArray
]

{ #category : 'comparing' }
LLVMIRContinuation >> hash [

	^ kind hash bitXor: arguments hash
]

{ #category : 'testing' }
LLVMIRContinuation >> isColdOrFallback [

	^ #(
		#coldGeneric
		#coldArithMixed
		#coldFloatBox
		#coldMarryThisContext
		#coldMarryForClosure
		#coldContextIvar
	) includes: kind
]

LLVMIRContinuation >> isSendFallback [

	^ #(
		#sendSelector
		#sendSuper
		#sendClosureValue
		#sendPic
		#sendPicSpecial
	) includes: kind
]

{ #category : 'accessing' }
LLVMIRContinuation >> kind [

	^ kind
]

{ #category : 'accessing' }
LLVMIRContinuation >> kind: aSymbol [

	kind := aSymbol
]

{ #category : 'printing' }
LLVMIRContinuation >> printOn: aStream [

	aStream
		nextPutAll: 'LLVMIRContinuation(';
		nextPutAll: kind asString.
	arguments isEmpty ifFalse: [
		aStream nextPutAll: ': '.
		arguments printOn: aStream ].
	aStream nextPut: $)
]
