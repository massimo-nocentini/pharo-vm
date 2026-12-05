"
Methods whose returns agree or disagree with their return types, for SlangReturnTypeCheckTest.  #user: uses the value of every method but the ones named unused...
"
Class {
	#name : 'SlangReturnTypeCheckTestClass',
	#superclass : 'SlangClass',
	#category : 'Slang-Tests',
	#package : 'Slang-Tests'
}

{ #category : 'agreeing' }
SlangReturnTypeCheckTestClass >> acceptedNilGuard: anInteger [

	<returnMismatch: #nilAsZero because: 'the callers test isNil'>
	anInteger < 0 ifTrue: [ ^ nil ].
	^ anInteger + 1
]

{ #category : 'agreeing' }
SlangReturnTypeCheckTestClass >> aVoidMethod: anInteger [

	<returnTypeC: #void>
	anInteger > 0 ifTrue: [ self error: 'positive' ]
]

{ #category : 'agreeing' }
SlangReturnTypeCheckTestClass >> endlessLoop: anInteger [

	<returnTypeC: #sqInt>
	[
	anInteger > 0 ifTrue: [ ^ anInteger ].
	true ] whileTrue
]

{ #category : 'agreeing' }
SlangReturnTypeCheckTestClass >> errorAtTheEnd: anInteger [

	<returnTypeC: #sqInt>
	anInteger > 0 ifTrue: [ ^ anInteger ].
	self error: 'not positive'
]

{ #category : 'disagreeing' }
SlangReturnTypeCheckTestClass >> fallsOffTheEnd: anInteger [

	<returnTypeC: #sqInt>
	anInteger > 0 ifTrue: [ ^ anInteger ].
	self aVoidMethod: anInteger
]

{ #category : 'disagreeing' }
SlangReturnTypeCheckTestClass >> integerAsPointer: aPointer [

	<returnTypeC: #'char *'>
	<var: #aPointer type: #'char *'>
	aPointer = 0 ifTrue: [ ^ 1 ].
	^ aPointer
]

{ #category : 'disagreeing' }
SlangReturnTypeCheckTestClass >> floatAsInteger: aDouble [

	<returnTypeC: #int>
	<var: #aDouble type: #double>
	^ aDouble
]

{ #category : 'disagreeing' }
SlangReturnTypeCheckTestClass >> nilGuard: anInteger [
	"As a ^nil guard in a plugin: C returns 0, which the caller takes for a value."

	anInteger < 0 ifTrue: [ ^ nil ].
	^ anInteger + 1
]

{ #category : 'disagreeing' }
SlangReturnTypeCheckTestClass >> oneArmedConditional: anInteger [

	^ anInteger > 0 ifTrue: [ anInteger + 1 ]
]

{ #category : 'disagreeing' }
SlangReturnTypeCheckTestClass >> pointerAsInteger: aPointer [

	<returnTypeC: #sqInt>
	<var: #aPointer type: #'char *'>
	^ aPointer
]

{ #category : 'agreeing' }
SlangReturnTypeCheckTestClass >> pointerOrNil: aPointer [
	"nil is NULL"

	<returnTypeC: #'char *'>
	<var: #aPointer type: #'char *'>
	aPointer = 0 ifTrue: [ ^ nil ].
	^ aPointer
]

{ #category : 'disagreeing' }
SlangReturnTypeCheckTestClass >> selfGuard: anInteger [

	<returnTypeC: #sqInt>
	anInteger < 0 ifTrue: [ ^ self ].
	^ anInteger + 1
]

{ #category : 'agreeing' }
SlangReturnTypeCheckTestClass >> unusedNilGuard: anInteger [
	"No caller uses its value"

	anInteger < 0 ifTrue: [ ^ nil ].
	^ anInteger + 1
]

{ #category : 'user' }
SlangReturnTypeCheckTestClass >> user: anInteger [

	| value pointer |
	<var: #pointer type: #'char *'>
	value := (self nilGuard: anInteger) + (self acceptedNilGuard: anInteger)
	         + (self selfGuard: anInteger) + (self oneArmedConditional: anInteger)
	         + (self fallsOffTheEnd: anInteger) + (self endlessLoop: anInteger)
	         + (self errorAtTheEnd: anInteger) + (self floatAsInteger: 1.5)
	         + (self pointerAsInteger: pointer) + (self voidAsValue: anInteger).
	pointer := self integerAsPointer: (self pointerOrNil: pointer).
	self unusedNilGuard: value.
	self valueInVoid: value.
	self voidTailCall: value
]

{ #category : 'disagreeing' }
SlangReturnTypeCheckTestClass >> valueInVoid: anInteger [

	<returnTypeC: #void>
	anInteger > 0 ifTrue: [ ^ anInteger ].
	^ 0
]

{ #category : 'disagreeing' }
SlangReturnTypeCheckTestClass >> voidAsValue: anInteger [

	<returnTypeC: #sqInt>
	anInteger > 0 ifTrue: [ ^ self aVoidMethod: anInteger ].
	^ anInteger
]

{ #category : 'agreeing' }
SlangReturnTypeCheckTestClass >> voidTailCall: anInteger [
	"^self foo in a void method means self foo. ^self"

	<returnTypeC: #void>
	anInteger > 0 ifTrue: [ ^ self aVoidMethod: anInteger ].
	^ self nilGuard: anInteger
]
