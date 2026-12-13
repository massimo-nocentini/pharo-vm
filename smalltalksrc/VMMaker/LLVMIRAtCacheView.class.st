"
0-based C pointer view (`uint64_t *`) into LLVMIRBytecodeSimulator's 512-word
AtCache array, preserving the exact Spur64 AtCache overlap where entry field 4
(`AtCacheFixedFields`) overlaps the next entry's word 0.
"
Class {
	#name : 'LLVMIRAtCacheView',
	#superclass : 'Object',
	#instVars : [
		'words',
		'baseWordIndex'
	],
	#category : 'VMMaker-LLVMIR-Simulation',
	#package : 'VMMaker',
	#tag : 'LLVMIR-Simulation'
}

{ #category : 'instance creation' }
LLVMIRAtCacheView class >> words: anArray baseWordIndex: zeroBasedIndex [

	^ self new
		words: anArray;
		baseWordIndex: zeroBasedIndex;
		yourself
]

{ #category : 'accessing' }
LLVMIRAtCacheView >> at: zeroBasedOffset [
	"C `c[zeroBasedOffset]` indexing into the 512-word AtCache (1-based Smalltalk Array)."

	| idx |
	idx := baseWordIndex + zeroBasedOffset + 1.
	self assert: (idx >= 1 and: [ idx <= words size ]).
	^ words at: idx
]

{ #category : 'accessing' }
LLVMIRAtCacheView >> at: zeroBasedOffset put: aUint64 [

	| idx |
	idx := baseWordIndex + zeroBasedOffset + 1.
	self assert: (idx >= 1 and: [ idx <= words size ]).
	words at: idx put: (aUint64 bitAnd: 16rFFFFFFFFFFFFFFFF)
]

{ #category : 'accessing' }
LLVMIRAtCacheView >> baseWordIndex: anInteger [

	baseWordIndex := anInteger
]

{ #category : 'accessing' }
LLVMIRAtCacheView >> words: anArray [

	words := anArray
]
