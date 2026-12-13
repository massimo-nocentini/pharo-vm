"
Exact IEEE-754 binary64 <-> Smalltalk Float bit-punning helper for
LLVMIRBytecodeSimulator.

Preserves -0.0, +0.0, subnormals, +/-Inf, quiet/signalling NaNs, and
Spur64 SmallFloat64 exponent boundaries without normalising via `+ 0.0`.
"
Class {
	#name : 'LLVMIRFloatBits',
	#superclass : 'Object',
	#category : 'VMMaker-LLVMIR-Simulation',
	#package : 'VMMaker',
	#tag : 'LLVMIR-Simulation'
}

{ #category : 'conversion' }
LLVMIRFloatBits class >> bitsFromDouble: aFloat [
	"Return the exact unsigned 64-bit IEEE-754 representation of aFloat."

	| hi lo |
	hi := aFloat basicAt: 1.
	lo := aFloat basicAt: 2.
	^ ((hi bitAnd: 16rFFFFFFFF) bitShift: 32) bitOr: (lo bitAnd: 16rFFFFFFFF)
]

{ #category : 'conversion' }
LLVMIRFloatBits class >> doubleFromBits: anUnsigned64 [
	"Return a Float whose exact 64-bit IEEE-754 bit pattern is anUnsigned64."

	| f hi lo |
	hi := (anUnsigned64 bitShift: -32) bitAnd: 16rFFFFFFFF.
	lo := anUnsigned64 bitAnd: 16rFFFFFFFF.
	f := BoxedFloat64 basicNew: 2.
	f basicAt: 1 put: hi.
	f basicAt: 2 put: lo.
	^ f
]
