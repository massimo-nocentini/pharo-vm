"
Property & boundary tests verifying Spur64 bit-twiddling idioms, IEEE-754
SmallFloat64 bit-punning, and fixed-width overflow operations in
LLVMIRBytecodes against plain mathematical definitions.
"
Class {
	#name : 'LLVMIRSpecPropertyTest',
	#superclass : 'TestCase',
	#pools : [
		'LLVMIRSpur64Constants'
	],
	#category : 'VMMakerTests-LLVMIR',
	#package : 'VMMakerTests',
	#tag : 'LLVMIR'
}

{ #category : 'tests' }
LLVMIRSpecPropertyTest >> testFloatBitsRoundTrip [

	| cases |
	cases := {
		0.0.
		-0.0.
		1.0.
		-1.0.
		1.5.
		-1.5.
		Float fminDenormalized.
		Float fminDenormalized negated.
		(2.0 raisedTo: -126).
		(2.0 raisedTo: -127).
		(2.0 raisedTo: 127).
		(2.0 raisedTo: 128).
		Float infinity.
		Float negativeInfinity.
		Float nan
	}.
	cases do: [ :f |
		| bits f2 |
		bits := LLVMIRFloatBits bitsFromDouble: f.
		f2 := LLVMIRFloatBits doubleFromBits: bits.
		self assert: (LLVMIRFloatBits bitsFromDouble: f2) equals: bits.
		self assert: f2 isNaN equals: f isNaN ].

	"Sign bit of -0.0 must be preserved (never collapsed to +0.0)"
	self assert: (LLVMIRFloatBits bitsFromDouble: -0.0) equals: 16r8000000000000000.
	self assert: (LLVMIRFloatBits bitsFromDouble: 0.0) equals: 0
]

{ #category : 'tests' }
LLVMIRSpecPropertyTest >> testSigned64OverflowArithmetic [

	| sim int64Min int64Max out |
	sim := LLVMIRBytecodeSimulator new.
	int64Min := -9223372036854775808.
	int64Max := 9223372036854775807.

	self deny: (sim add: int64Max with: 0 overflowInto: [ :v | out := v ]).
	self assert: out equals: int64Max.

	self assert: (sim add: int64Max with: 1 overflowInto: [ :v | out := v ]).
	self assert: out equals: int64Min.

	self assert: (sim add: int64Min with: -1 overflowInto: [ :v | out := v ]).
	self assert: out equals: int64Max.

	self assert: (sim sub: int64Min with: 1 overflowInto: [ :v | out := v ]).
	self assert: out equals: int64Max.

	self deny: (sim sub: int64Min with: 0 overflowInto: [ :v | out := v ]).
	self assert: out equals: int64Min
]

{ #category : 'tests' }
LLVMIRSpecPropertyTest >> testSmallFloat64EncodeDecodeBoundaries [

	| sim smallValues boxedValues |
	sim := LLVMIRBytecodeSimulator new.
	smallValues := {
		0.0.
		-0.0.
		1.0.
		-1.0.
		3.141592653589793.
		(2.0 raisedTo: -126).
		(2.0 raisedTo: 127).
		(2.0 raisedTo: 128) * (2.0 - (2.0 raisedTo: -52))
	}.
	smallValues do: [ :f |
		| cont oop decoded |
		sim resetStack.
		cont := sim spur64FinishFloat: f.
		self assert: cont kind equals: #dispatchNext.
		oop := sim stackTop.
		self assert: (sim oopIsSfloat: oop).
		decoded := sim spur64SfloatVal: oop.
		self assert: (LLVMIRFloatBits bitsFromDouble: decoded) equals: (LLVMIRFloatBits bitsFromDouble: f) ].

	boxedValues := {
		Float fminDenormalized.
		(2.0 raisedTo: -127).
		(2.0 raisedTo: 129).
		Float infinity.
		Float negativeInfinity.
		Float nan
	}.
	boxedValues do: [ :f |
		| cont |
		sim resetStack.
		cont := sim spur64FinishFloat: f.
		self assert: cont kind equals: #coldFloatBox ]
]

{ #category : 'tests' }
LLVMIRSpecPropertyTest >> testSmallInteger61BitRangeTrick [
	"Verify `((((uint64_t)x >> 60) + 1) & 15) <= 1` matches `x between: -2^60 and: 2^60 - 1`."

	| sim minSmi maxSmi boundaries rng |
	sim := LLVMIRBytecodeSimulator new.
	minSmi := (1 bitShift: 60) negated.
	maxSmi := (1 bitShift: 60) - 1.
	boundaries := {
		-9223372036854775808.
		minSmi - 2.
		minSmi - 1.
		minSmi.
		minSmi + 1.
		-1.
		0.
		1.
		maxSmi - 1.
		maxSmi.
		maxSmi + 1.
		maxSmi + 2.
		9223372036854775807
	}.
	boundaries do: [ :x |
		| fast exact |
		fast := (((sim lshr: (sim u64: x) by: 60) + 1) bitAnd: 15) <= 1.
		exact := x >= minSmi and: [ x <= maxSmi ].
		self assert: fast equals: exact ].

	rng := Random seed: 42.
	500 timesRepeat: [
		| hi lo u64 x fast exact |
		hi := rng nextInteger: 16rFFFFFFFF.
		lo := rng nextInteger: 16rFFFFFFFF.
		u64 := ((hi - 1) bitShift: 32) bitOr: (lo - 1).
		x := sim i64: u64.
		fast := (((sim lshr: (sim u64: x) by: 60) + 1) bitAnd: 15) <= 1.
		exact := x >= minSmi and: [ x <= maxSmi ].
		self assert: fast equals: exact ]
]

{ #category : 'tests' }
LLVMIRSpecPropertyTest >> testHandlersMatchPlainSmalltalkArithmetic [
	"Differential property check: bcSendAdd/Sub/Mul/Div/Mod/Intdiv/Bitshift on random
	 SmallInteger inputs must match plain Smalltalk arithmetic or cleanly bail to coldGeneric."

	| sim rng minSmi maxSmi |
	sim := LLVMIRBytecodeSimulator new.
	rng := Random seed: 2026.
	minSmi := (1 bitShift: 60) negated.
	maxSmi := (1 bitShift: 60) - 1.

	80 timesRepeat: [
		| x y cont exact sh shifted |
		x := (rng nextInteger: 200000) - 100000.
		y := (rng nextInteger: 200000) - 100000.

		"Add"
		sim resetStack; push: (sim smiFrom: x); push: (sim smiFrom: y).
		cont := sim runHandler: #bcSendAdd.
		self assert: cont kind equals: #dispatchNext.
		self assert: (sim ashr: sim stackTop by: 3) equals: x + y.

		"Sub"
		sim resetStack; push: (sim smiFrom: x); push: (sim smiFrom: y).
		cont := sim runHandler: #bcSendSub.
		self assert: cont kind equals: #dispatchNext.
		self assert: (sim ashr: sim stackTop by: 3) equals: x - y.

		"Mul"
		sim resetStack; push: (sim smiFrom: x); push: (sim smiFrom: y).
		cont := sim runHandler: #bcSendMul.
		exact := x * y.
		(exact >= minSmi and: [ exact <= maxSmi ])
			ifTrue: [
				self assert: cont kind equals: #dispatchNext.
				self assert: (sim ashr: sim stackTop by: 3) equals: exact ]
			ifFalse: [ self assert: cont kind equals: #coldGeneric ].

		"Positive div/mod/intdiv"
		(x > 0 and: [ y > 0 ]) ifTrue: [
			sim resetStack; push: (sim smiFrom: x); push: (sim smiFrom: y).
			cont := sim runHandler: #bcSendMod.
			self assert: cont kind equals: #dispatchNext.
			self assert: (sim ashr: sim stackTop by: 3) equals: x \\ y.

			sim resetStack; push: (sim smiFrom: x); push: (sim smiFrom: y).
			cont := sim runHandler: #bcSendIntdiv.
			self assert: cont kind equals: #dispatchNext.
			self assert: (sim ashr: sim stackTop by: 3) equals: x // y.

			sim resetStack; push: (sim smiFrom: x); push: (sim smiFrom: y).
			cont := sim runHandler: #bcSendDiv.
			(x \\ y = 0)
				ifTrue: [
					self assert: cont kind equals: #dispatchNext.
					self assert: (sim ashr: sim stackTop by: 3) equals: x // y ]
				ifFalse: [ self assert: cont kind equals: #coldGeneric ] ].

		"BitShift across [-63..63]"
		sh := (rng nextInteger: 127) - 64.
		sim resetStack; push: (sim smiFrom: x); push: (sim smiFrom: sh).
		cont := sim runHandler: #bcSendBitshift.
		shifted := x bitShift: sh.
		((sh >= -61 and: [ sh <= 60 ]) and: [ shifted >= minSmi and: [ shifted <= maxSmi ] ])
			ifTrue: [
				self assert: cont kind equals: #dispatchNext.
				self assert: (sim ashr: sim stackTop by: 3) equals: shifted ]
			ifFalse: [ self assert: cont kind equals: #coldGeneric ] ]
]

{ #category : 'tests' }
LLVMIRSpecPropertyTest >> testUnsigned64WraparoundSubtraction [

	| sim |
	sim := LLVMIRBytecodeSimulator new.
	self assert: (sim subU64: 0 by: 1) equals: 16rFFFFFFFFFFFFFFFF.
	self assert: (sim subU64: 1 by: 1) equals: 0.
	self assert: (sim subU64: 5 by: 10) equals: 16rFFFFFFFFFFFFFFFB
]
