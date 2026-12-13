"
Sparse region-backed little-endian Spur64 memory for LLVMIRBytecodeSimulator.

Supports distinct OldSpace, NewSpace (Eden), and PermSpace (0x20000000000)
regions over ByteArrays, composing 64-bit loads/stores from 32-bit operations
to avoid VM 64-bit integer accessor quirks.
"
Class {
	#name : 'LLVMIRSimulatedMemory',
	#superclass : 'Object',
	#instVars : [
		'regions'
	],
	#category : 'VMMaker-LLVMIR-Simulation',
	#package : 'VMMaker',
	#tag : 'LLVMIR-Simulation'
}

{ #category : 'regions' }
LLVMIRSimulatedMemory >> addRegionAt: baseAddress size: byteSize [

	regions add: { baseAddress. ByteArray new: byteSize }
]

{ #category : 'initialization' }
LLVMIRSimulatedMemory >> initialize [

	super initialize.
	regions := OrderedCollection new
]

{ #category : 'memory access' }
LLVMIRSimulatedMemory >> ldbu: base off: byteOff [

	| addr |
	addr := base + byteOff.
	self withRegionFor: addr size: 1 do: [ :bytes :offset |
		^ bytes at: offset + 1 ]
]

{ #category : 'memory access' }
LLVMIRSimulatedMemory >> ldq: base off: byteOff [

	| lo hi |
	lo := self ldw: base off: byteOff.
	hi := self ldw: base off: byteOff + 4.
	^ ((hi bitAnd: 16rFFFFFFFF) bitShift: 32) bitOr: (lo bitAnd: 16rFFFFFFFF)
]

{ #category : 'memory access' }
LLVMIRSimulatedMemory >> ldw: base off: byteOff [

	| addr |
	addr := base + byteOff.
	self withRegionFor: addr size: 4 do: [ :bytes :offset |
		^ (bytes at: offset + 1)
			bitOr: (((bytes at: offset + 2) bitShift: 8)
			bitOr: (((bytes at: offset + 3) bitShift: 16)
			bitOr: ((bytes at: offset + 4) bitShift: 24))) ]
]

{ #category : 'memory access' }
LLVMIRSimulatedMemory >> stb: base off: byteOff val: aUint32 [

	| addr |
	addr := base + byteOff.
	self withRegionFor: addr size: 1 do: [ :bytes :offset |
		bytes at: offset + 1 put: (aUint32 bitAnd: 16rFF) ]
]

{ #category : 'memory access' }
LLVMIRSimulatedMemory >> stq: base off: byteOff val: aUint64 [

	self stw: base off: byteOff val: (aUint64 bitAnd: 16rFFFFFFFF).
	self stw: base off: byteOff + 4 val: ((aUint64 bitShift: -32) bitAnd: 16rFFFFFFFF)
]

{ #category : 'memory access' }
LLVMIRSimulatedMemory >> stw: base off: byteOff val: aUint32 [

	| addr |
	addr := base + byteOff.
	self withRegionFor: addr size: 4 do: [ :bytes :offset |
		bytes at: offset + 1 put: (aUint32 bitAnd: 16rFF).
		bytes at: offset + 2 put: ((aUint32 bitShift: -8) bitAnd: 16rFF).
		bytes at: offset + 3 put: ((aUint32 bitShift: -16) bitAnd: 16rFF).
		bytes at: offset + 4 put: ((aUint32 bitShift: -24) bitAnd: 16rFF) ]
]

{ #category : 'private' }
LLVMIRSimulatedMemory >> withRegionFor: address size: accessSize do: aBlock [

	regions do: [ :entry |
		| base bytes rel |
		base := entry first.
		bytes := entry second.
		rel := address - base.
		(rel >= 0 and: [ rel + accessSize <= bytes size ]) ifTrue: [
			^ aBlock value: bytes value: rel ] ].
	self error: 'Simulated memory fault at address 0x' , (address printStringBase: 16) , ' (size ' , accessSize asString , ')'
]
