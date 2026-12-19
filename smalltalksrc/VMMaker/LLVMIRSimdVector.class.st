"
Simulation 128-bit SIMD vector value for LLVMIRSimdPrimitives.

Models Clang vector_size(16) types (`v16u8`, `v16i8`, `v4u32`, `v4i32`,
`v4f32`, `v2f64`) with exact lane-wise arithmetic, comparisons, bitmasks,
shufflevector permutations, and zero-overread masked tail loads/stores.
"
Class {
	#name : 'LLVMIRSimdVector',
	#superclass : 'Object',
	#instVars : [
		'kind',
		'lanes'
	],
	#category : 'VMMaker-LLVMIR',
	#package : 'VMMaker',
	#tag : 'LLVMIR'
}

{ #category : 'instance creation' }
LLVMIRSimdVector class >> kind: aSymbol lanes: anArray [

	^ self new
		  kind: aSymbol;
		  lanes: anArray;
		  yourself
]

{ #category : 'instance creation' }
LLVMIRSimdVector class >> splat: aValue kind: aSymbol width: laneCount [

	^ self kind: aSymbol lanes: (Array new: laneCount withAll: aValue)
]

{ #category : 'operations' }
LLVMIRSimdVector >> anyMaskNonZero [

	^ lanes anySatisfy: [ :lane | lane ~= 0 ]
]

{ #category : 'accessing' }
LLVMIRSimdVector >> at: zeroBasedIndex [

	^ lanes at: zeroBasedIndex + 1
]

{ #category : 'operations' }
LLVMIRSimdVector >> bitNotI32 [

	^ self class
		  kind: #v4i32
		  lanes: (lanes collect: [ :lane | lane = 0 ifTrue: [ -1 ] ifFalse: [ 0 ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> bitOr: other [

	^ self class
		  kind: kind
		  lanes: ((1 to: lanes size) collect: [ :i |
				   (lanes at: i) bitOr: (other lanes at: i) ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> f32Add: other [

	^ self class
		  kind: #v4f32
		  lanes: ((1 to: 4) collect: [ :i |
				   self roundToF32: (lanes at: i) + (other lanes at: i) ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> f32EqMask: other [

	^ self class
		  kind: #v4i32
		  lanes: ((1 to: 4) collect: [ :i |
				   | a b |
				   a := lanes at: i.
				   b := other lanes at: i.
				   ((a isNaN or: [ b isNaN ]) not and: [ a = b ])
					   ifTrue: [ -1 ]
					   ifFalse: [ 0 ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> f32Mul: other [

	^ self class
		  kind: #v4f32
		  lanes: ((1 to: 4) collect: [ :i |
				   self roundToF32: (lanes at: i) * (other lanes at: i) ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> f64Add: other [

	^ self class
		  kind: #v2f64
		  lanes: ((1 to: 2) collect: [ :i | (lanes at: i) + (other lanes at: i) ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> f64Mul: other [

	^ self class
		  kind: #v2f64
		  lanes: ((1 to: 2) collect: [ :i | (lanes at: i) * (other lanes at: i) ])
]

{ #category : 'accessing' }
LLVMIRSimdVector >> kind [

	^ kind
]

{ #category : 'accessing' }
LLVMIRSimdVector >> kind: aSymbol [

	kind := aSymbol
]

{ #category : 'accessing' }
LLVMIRSimdVector >> lanes [

	^ lanes
]

{ #category : 'accessing' }
LLVMIRSimdVector >> lanes: anArray [

	lanes := anArray
]

{ #category : 'private' }
LLVMIRSimdVector >> roundToF32: aFloat [

	| arr |
	arr := Float32Array new: 1.
	arr at: 1 put: aFloat asFloat.
	^ arr at: 1
]

{ #category : 'operations' }
LLVMIRSimdVector >> shuffleWith: other mask: indexArray [

	| n |
	n := lanes size.
	^ self class
		  kind: kind
		  lanes: (indexArray collect: [ :idx |
				   idx < n
					   ifTrue: [ lanes at: idx + 1 ]
					   ifFalse: [ other lanes at: idx - n + 1 ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> u8EqMask: other [

	^ self class
		  kind: #v16i8
		  lanes: ((1 to: 16) collect: [ :i |
				   (lanes at: i) = (other lanes at: i)
					   ifTrue: [ -1 ]
					   ifFalse: [ 0 ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> u8NeqMask: other [

	^ self class
		  kind: #v16i8
		  lanes: ((1 to: 16) collect: [ :i |
				   (lanes at: i) ~= (other lanes at: i)
					   ifTrue: [ -1 ]
					   ifFalse: [ 0 ] ])
]
