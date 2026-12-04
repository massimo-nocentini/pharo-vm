"
I am a SlangTyper that visits the methods in the order of their selectors, ascending or descending (see SlangTypeInferenceOrderTest).
"
Class {
	#name : 'SlangTyperInSelectorOrder',
	#superclass : 'SlangTyper',
	#instVars : [
		'descending'
	],
	#category : 'Slang-Tests',
	#package : 'Slang-Tests'
}

{ #category : 'accessing' }
SlangTyperInSelectorOrder >> descending: aBoolean [

	descending := aBoolean
]

{ #category : 'type inference' }
SlangTyperInSelectorOrder >> methodsToType [

	^ super methodsToType asArray sort: [ :a :b |
		  descending
			  ifTrue: [ a selector >= b selector ]
			  ifFalse: [ a selector <= b selector ] ]
]
