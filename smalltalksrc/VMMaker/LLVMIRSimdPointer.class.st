"
Simulation pointer wrapper for LLVMIRSimdPrimitives.

Provides 0-based C pointer arithmetic (`+`, `at:`, `at:put:`) over Pharo
ByteArray, Float32Array, Float64Array, or WordArray buffers so every SIMD
kernel in LLVMIRSimdPrimitives executes directly in Pharo without compiling C.
"
Class {
	#name : 'LLVMIRSimdPointer',
	#superclass : 'Object',
	#instVars : [
		'buffer',
		'offset'
	],
	#category : 'VMMaker-LLVMIR',
	#package : 'VMMaker',
	#tag : 'LLVMIR'
}

{ #category : 'instance creation' }
LLVMIRSimdPointer class >> on: aBuffer [

	^ self on: aBuffer offset: 0
]

{ #category : 'instance creation' }
LLVMIRSimdPointer class >> on: aBuffer offset: zeroBasedOffset [

	^ self new
		  buffer: aBuffer;
		  offset: zeroBasedOffset;
		  yourself
]

{ #category : 'arithmetic' }
LLVMIRSimdPointer >> + delta [

	^ self class on: buffer offset: offset + delta
]

{ #category : 'comparing' }
LLVMIRSimdPointer >> = anObject [

	self == anObject ifTrue: [ ^ true ].
	anObject class == self class ifFalse: [ ^ false ].
	^ buffer == anObject buffer and: [ offset = anObject offset ]
]

{ #category : 'accessing' }
LLVMIRSimdPointer >> at: zeroBasedIndex [

	^ buffer at: offset + zeroBasedIndex + 1
]

{ #category : 'accessing' }
LLVMIRSimdPointer >> at: zeroBasedIndex put: aValue [

	^ buffer at: offset + zeroBasedIndex + 1 put: aValue
]

{ #category : 'accessing' }
LLVMIRSimdPointer >> buffer [

	^ buffer
]

{ #category : 'accessing' }
LLVMIRSimdPointer >> buffer: aBuffer [

	buffer := aBuffer
]

{ #category : 'comparing' }
LLVMIRSimdPointer >> hash [

	^ buffer identityHash bitXor: offset hash
]

{ #category : 'accessing' }
LLVMIRSimdPointer >> offset [

	^ offset
]

{ #category : 'accessing' }
LLVMIRSimdPointer >> offset: anInteger [

	offset := anInteger
]
