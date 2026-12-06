"
SlangReturnTypeChecker reports the methods whose returns disagree with their return types, once per method and category (see its class comment); the methods of SlangReturnTypeCheckTestClass agree or disagree as their categories say.
"
Class {
	#name : 'SlangReturnTypeCheckTest',
	#superclass : 'SlangAbstractTestCase',
	#instVars : [
		'savedSetting',
		'mismatches'
	],
	#category : 'Slang-Tests',
	#package : 'Slang-Tests'
}

{ #category : 'accessing' }
SlangReturnTypeCheckTest >> categoriesOf: aSelector [

	^ (mismatches
		   detect: [ :each | each key selector = aSelector ]
		   ifNone: [ ^ #(  ) asSet ]) value
		  collect: [ :each | each first ]
		  as: Set
]

{ #category : 'running' }
SlangReturnTypeCheckTest >> inferTypes [

	| typer |
	ccg addClass: SlangReturnTypeCheckTestClass.
	typer := (SlangTyper on: ccg)
		         stopOnErrors: false;
		         yourself.
	typer inferTypes.
	mismatches := typer returnTypeMismatches
]

{ #category : 'running' }
SlangReturnTypeCheckTest >> setUp [

	super setUp.
	savedSetting := SlangReturnTypeChecker classPool at: #MismatchesAreErrors.
	SlangReturnTypeChecker mismatchesAreErrors: false
]

{ #category : 'running' }
SlangReturnTypeCheckTest >> tearDown [

	SlangReturnTypeChecker mismatchesAreErrors: savedSetting.
	super tearDown
]

{ #category : 'tests' }
SlangReturnTypeCheckTest >> testAgreeingMethodsAreNotReported [

	self inferTypes.
	#( acceptedNilGuard: aVoidMethod: caseOfReturnsInEveryCase: endlessLoop: errorAtTheEnd:
	   pointerOrNil: unusedNilGuard: user: voidTailCall: ) do: [ :selector |
		self assert: (self categoriesOf: selector) isEmpty ]
]

{ #category : 'tests' }
SlangReturnTypeCheckTest >> testCategories [

	self inferTypes.
	{
		(#nilGuard: -> #( nilAsZero )).
		(#oneArmedConditional: -> #( nilAsZero )).
		(#selfGuard: -> #( selfAsZero )).
		(#fallsOffTheEnd: -> #( fallsOffEnd )).
		(#valueInVoid: -> #( valueInVoid )).
		(#voidAsValue: -> #( voidAsValue )).
		(#integerAsPointer: -> #( integerAsPointer )).
		(#pointerAsInteger: -> #( pointerAsInteger )).
		(#floatAsInteger: -> #( floatAsInteger )).
		(#caseOfFloat: -> #( floatAsInteger )).
		(#caseOfOtherwiseFloat: -> #( floatAsInteger )).
		(#caseOfOtherwiseFalls: -> #( fallsOffEnd )).
		(#cppIfOneArmedFloat: -> #( floatAsInteger )).
		(#ifNilOneArmed: -> #( floatAsInteger )).
		(#ifNotNilOneArmed: -> #( floatAsInteger nilAsZero )).
		(#primitiveHelperFloat: -> #( floatAsInteger )) } do: [ :each |
		self assert: (self categoriesOf: each key) equals: each value asSet ]
]

{ #category : 'tests' }
SlangReturnTypeCheckTest >> testEachMethodIsReportedOnce [

	self inferTypes.
	self
		assert: (mismatches collect: [ :each | each key selector ]) asSet size
		equals: mismatches size.
	self assert: ((mismatches detect: [ :each | each key selector = #valueInVoid: ]) value
			 collect: [ :each | each first ]) asArray
		equals: #( valueInVoid valueInVoid )
]

{ #category : 'tests' }
SlangReturnTypeCheckTest >> testMismatchesAreErrorsWhenSet [

	SlangReturnTypeChecker mismatchesAreErrors: true.
	self should: [ self inferTypes ] raise: SlangReturnTypeMismatchError
]

{ #category : 'tests' }
SlangReturnTypeCheckTest >> testReturnTypesAreUnchanged [
	"The check only reads: the types are the ones SlangTyper gives."

	self inferTypes.
	self assert: (ccg methodNamed: #nilGuard:) returnType equals: #sqInt.
	self assert: (ccg methodNamed: #valueInVoid:) returnType equals: #void.
	self assert: (ccg methodNamed: #integerAsPointer:) returnType equals: #'char *'
]
