"
Methods whose types SlangTyper used to infer differently depending on whether it visited a method before or after the callees its types depend on (see SlangTypeInferenceOrderTest).  In ascending selector order the callers come before the callees, in descending order after them; #mixedReturns: comes after #unsignedCallee: and before #aSignedCallee: in descending order.
"
Class {
	#name : 'SlangTypeInferenceOrderTestClass',
	#superclass : 'SlangClass',
	#category : 'Slang-Tests',
	#package : 'Slang-Tests'
}

{ #category : 'callees' }
SlangTypeInferenceOrderTestClass >> aSignedCallee: anInteger [

	^ anInteger asInteger
]

{ #category : 'callers' }
SlangTypeInferenceOrderTestClass >> conditionalOfACallee: anInteger [
	"As cacheTag in StackToRegisterMappingCogit>>#populate:withPICInfoFor:firstCacheTag: and the
	 return of Spur32BitMemoryManager>>#methodDictionaryHash:mask:, result is a conditional of
	 an usqInt and an int: usqInt; not sqInt, which a default for the type of unsignedCallee: gave
	 when this method was visited before it."

	| result |
	result := anInteger > 0
		          ifTrue: [ self unsignedCallee: anInteger ]
		          ifFalse: [ 0 ].
	^ result
]

{ #category : 'callers' }
SlangTypeInferenceOrderTestClass >> flagFromAChainedAssignment: anInteger [
	"As canRetry in StackInterpreter>>#retryPrimitiveOnFailure: flag is assigned other (false, an
	 int), then isPositive: (a sqInt), which, as int and sqInt have the same size on 32 bits,
	 promote to int, the first; not to sqInt, which a default for the type of other gave when
	 isPositive: was typed before the first visit of this method."

	| flag other |
	flag := other := false.
	anInteger > 0 ifTrue: [ flag := self isPositive: anInteger ].
	^ flag
]

{ #category : 'callees' }
SlangTypeInferenceOrderTestClass >> isPositive: anInteger [

	^ anInteger > 0
]

{ #category : 'callers' }
SlangTypeInferenceOrderTestClass >> mixedReturns: anInteger [
	"As SpurMemoryManager>>#numPointerSlotsOf:, returns an usqInt and a sqInt, harmonized to sqInt
	 (MLVMCCodeGenerator>>#harmonizeReturnTypesIn:); not usqInt, which ignoring the return of
	 signed + 1 gave when unsignedCallee: was typed and signed not yet."

	| signed |
	signed := self aSignedCallee: anInteger.
	anInteger > 0 ifTrue: [ ^ self unsignedCallee: anInteger ].
	^ signed + 1
]

{ #category : 'callees' }
SlangTypeInferenceOrderTestClass >> unsignedCallee: anInteger [

	^ anInteger asUnsignedInteger
]
