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
LLVMIRSimdVector class >> matrixLoadFrom: ptr rows: r cols: c stride: stride kind: aSymbol f32: isF32 [

	| arr |
	arr := Array new: r * c.
	0 to: c - 1 do: [ :col |
		0 to: r - 1 do: [ :row |
			| v |
			v := ptr at: col * stride + row.
			isF32 ifTrue: [
				| f32Arr |
				f32Arr := Float32Array new: 1.
				f32Arr at: 1 put: v asFloat.
				v := f32Arr at: 1 ]
				ifFalse: [ v := v asFloat ].
			arr at: col * r + row + 1 put: v ] ].
	^ self kind: aSymbol lanes: arr
]

{ #category : 'instance creation' }
LLVMIRSimdVector class >> splat: aValue kind: aSymbol width: laneCount [

	^ self kind: aSymbol lanes: (Array new: laneCount withAll: aValue)
]

{ #category : 'instance creation' }
LLVMIRSimdVector class >> zeroMatrixRows: r cols: c kind: aSymbol f32: isF32 [

	| z |
	z := 0.0.
	isF32 ifTrue: [
		| arr |
		arr := Float32Array new: 1.
		arr at: 1 put: 0.0.
		z := arr at: 1 ].
	^ self splat: z kind: aSymbol width: r * c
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
LLVMIRSimdVector >> bitAnd: other [

	^ self class
		  kind: kind
		  lanes: ((1 to: lanes size) collect: [ :i |
				   (lanes at: i) bitAnd: (other lanes at: i) ])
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
LLVMIRSimdVector >> bitXor: other [

	^ self class
		  kind: kind
		  lanes: ((1 to: lanes size) collect: [ :i |
				   (lanes at: i) bitXor: (other lanes at: i) ])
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
LLVMIRSimdVector >> f64Max: other [

	^ self class
		  kind: #v2f64
		  lanes: ((1 to: 2) collect: [ :i |
				   | a b |
				   a := lanes at: i.
				   b := other lanes at: i.
				   a isNaN
					   ifTrue: [ a ]
					   ifFalse: [
						   b isNaN
							   ifTrue: [ b ]
							   ifFalse: [ a > b ifTrue: [ a ] ifFalse: [ b ] ] ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> f64Min: other [

	^ self class
		  kind: #v2f64
		  lanes: ((1 to: 2) collect: [ :i |
				   | a b |
				   a := lanes at: i.
				   b := other lanes at: i.
				   a isNaN
					   ifTrue: [ a ]
					   ifFalse: [
						   b isNaN
							   ifTrue: [ b ]
							   ifFalse: [ a < b ifTrue: [ a ] ifFalse: [ b ] ] ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> f64Mul: other [

	^ self class
		  kind: #v2f64
		  lanes: ((1 to: 2) collect: [ :i | (lanes at: i) * (other lanes at: i) ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> f64Sub: other [

	^ self class
		  kind: #v2f64
		  lanes: ((1 to: 2) collect: [ :i | (lanes at: i) - (other lanes at: i) ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> i32Add: other [

	^ self class
		  kind: #v4i32
		  lanes: ((1 to: 4) collect: [ :i |
				   self wrapI32: (lanes at: i) + (other lanes at: i) ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> i32Max: other [

	^ self class
		  kind: #v4i32
		  lanes: ((1 to: 4) collect: [ :i |
				   | a b |
				   a := lanes at: i.
				   b := other lanes at: i.
				   a > b ifTrue: [ a ] ifFalse: [ b ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> i32Min: other [

	^ self class
		  kind: #v4i32
		  lanes: ((1 to: 4) collect: [ :i |
				   | a b |
				   a := lanes at: i.
				   b := other lanes at: i.
				   a < b ifTrue: [ a ] ifFalse: [ b ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> i32Mul: other [

	^ self class
		  kind: #v4i32
		  lanes: ((1 to: 4) collect: [ :i |
				   self wrapI32: (lanes at: i) * (other lanes at: i) ])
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

{ #category : 'operations' }
LLVMIRSimdVector >> matrixAdd: other f32: isF32 [

	^ self class
		  kind: kind
		  lanes: ((1 to: lanes size) collect: [ :i |
				   | s |
				   s := (lanes at: i) + (other lanes at: i).
				   isF32
					   ifTrue: [ self roundToF32: s ]
					   ifFalse: [ s ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> matrixMultiplyWith: rhs rows: r inner: k cols: c kind: outKind f32: isF32 [

	| out |
	out := Array new: r * c.
	0 to: c - 1 do: [ :col |
		0 to: r - 1 do: [ :row |
			| sum |
			sum := k > 0
				       ifTrue: [
					       | a0 b0 |
					       a0 := lanes at: row + 1.
					       b0 := rhs lanes at: col * k + 1.
					       isF32
						       ifTrue: [ self roundToF32: a0 * b0 ]
						       ifFalse: [ a0 * b0 ] ]
				       ifFalse: [
					       isF32 ifTrue: [ self roundToF32: 0.0 ] ifFalse: [ 0.0 ] ].
			1 to: k - 1 do: [ :p |
				| a b prod |
				a := lanes at: p * r + row + 1.
				b := rhs lanes at: col * k + p + 1.
				prod := isF32
					        ifTrue: [ self roundToF32: a * b ]
					        ifFalse: [ a * b ].
				sum := isF32
					       ifTrue: [ self roundToF32: sum + prod ]
					       ifFalse: [ sum + prod ] ].
			out at: col * r + row + 1 put: sum ] ].
	^ self class kind: outKind lanes: out
]

{ #category : 'operations' }
LLVMIRSimdVector >> matrixScale: scalar f32: isF32 [

	| sc |
	sc := isF32 ifTrue: [ self roundToF32: scalar ] ifFalse: [ scalar asFloat ].
	^ self class
		  kind: kind
		  lanes: (lanes collect: [ :v |
				   isF32
					   ifTrue: [ self roundToF32: v * sc ]
					   ifFalse: [ v * sc ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> matrixStoreTo: ptr rows: r cols: c stride: stride [

	0 to: c - 1 do: [ :col |
		0 to: r - 1 do: [ :row |
			ptr at: col * stride + row put: (lanes at: col * r + row + 1) ] ]
]

{ #category : 'operations' }
LLVMIRSimdVector >> matrixTransposeRows: r cols: c kind: outKind [

	| out |
	out := Array new: r * c.
	0 to: c - 1 do: [ :col |
		0 to: r - 1 do: [ :row |
			out at: row * c + col + 1 put: (lanes at: col * r + row + 1) ] ].
	^ self class kind: outKind lanes: out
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
LLVMIRSimdVector >> u32Add: other [

	^ self class
		  kind: #v4u32
		  lanes: ((1 to: 4) collect: [ :i |
				   ((lanes at: i) + (other lanes at: i)) bitAnd: 16rFFFFFFFF ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> u32Max: other [

	^ self class
		  kind: #v4u32
		  lanes: ((1 to: 4) collect: [ :i |
				   | a b |
				   a := (lanes at: i) bitAnd: 16rFFFFFFFF.
				   b := (other lanes at: i) bitAnd: 16rFFFFFFFF.
				   a > b ifTrue: [ a ] ifFalse: [ b ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> u32Min: other [

	^ self class
		  kind: #v4u32
		  lanes: ((1 to: 4) collect: [ :i |
				   | a b |
				   a := (lanes at: i) bitAnd: 16rFFFFFFFF.
				   b := (other lanes at: i) bitAnd: 16rFFFFFFFF.
				   a < b ifTrue: [ a ] ifFalse: [ b ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> u32Mul: other [

	^ self class
		  kind: #v4u32
		  lanes: ((1 to: 4) collect: [ :i |
				   ((lanes at: i) * (other lanes at: i)) bitAnd: 16rFFFFFFFF ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> u32NeqMask: other [

	^ self class
		  kind: #v4i32
		  lanes: ((1 to: 4) collect: [ :i |
				   ((lanes at: i) bitAnd: 16rFFFFFFFF) ~= ((other lanes at: i) bitAnd: 16rFFFFFFFF)
					   ifTrue: [ -1 ]
					   ifFalse: [ 0 ] ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> u32Shl: count [

	^ self class
		  kind: #v4u32
		  lanes: ((1 to: 4) collect: [ :i |
				   (((lanes at: i) bitAnd: 16rFFFFFFFF) bitShift: count) bitAnd: 16rFFFFFFFF ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> u32Shr: count [

	^ self class
		  kind: #v4u32
		  lanes: ((1 to: 4) collect: [ :i |
				   ((lanes at: i) bitAnd: 16rFFFFFFFF) bitShift: count negated ])
]

{ #category : 'operations' }
LLVMIRSimdVector >> u32Sub: other [

	^ self class
		  kind: #v4u32
		  lanes: ((1 to: 4) collect: [ :i |
				   ((lanes at: i) - (other lanes at: i)) bitAnd: 16rFFFFFFFF ])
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

{ #category : 'private' }
LLVMIRSimdVector >> wrapI32: anInteger [

	| u |
	u := anInteger bitAnd: 16rFFFFFFFF.
	^ u >= 16r80000000
		  ifTrue: [ u - 16r100000000 ]
		  ifFalse: [ u ]
]
