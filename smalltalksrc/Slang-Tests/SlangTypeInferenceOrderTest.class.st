"
SlangTyper must infer the same types whatever the order in which it visits the methods: with API methods, VMMaker's code generators give them in the order of their identity hashes, which changes from run to run, and two generations of the same sources gave different C.  Each scenario of SlangTypeInferenceOrderTestClass is typed visiting the methods in ascending and in descending selector order (SlangTyperInSelectorOrder): one of them visits a method before the callee that its types depend on.
"
Class {
	#name : 'SlangTypeInferenceOrderTest',
	#superclass : 'SlangAbstractTestCase',
	#instVars : [
		'savedBytesPerOop',
		'savedBytesPerWord'
	],
	#category : 'Slang-Tests',
	#package : 'Slang-Tests'
}

{ #category : 'running' }
SlangTypeInferenceOrderTest >> inferTypesDescending: descending [

	ccg addClass: SlangTypeInferenceOrderTestClass.
	(SlangTyperInSelectorOrder on: ccg)
		descending: descending;
		stopOnErrors: true;
		inferTypes
]

{ #category : 'running' }
SlangTypeInferenceOrderTest >> setUp [
	"Promoting sqInt and usqInt needs the size of an oop.  Use 4 bytes, as on a 32-bit VM, where
	 int and sqInt have the same size (see the comment of #flagFromAChainedAssignment:);
	 tearDown restores the sizes."

	super setUp.
	savedBytesPerOop := ccg vmmakerConfiguration bytesPerOop.
	savedBytesPerWord := ccg vmmakerConfiguration bytesPerWord.
	ccg vmmakerConfiguration
		bytesPerOop: 4;
		bytesPerWord: 4
]

{ #category : 'running' }
SlangTypeInferenceOrderTest >> tearDown [

	ccg vmmakerConfiguration
		bytesPerOop: savedBytesPerOop;
		bytesPerWord: savedBytesPerWord.
	super tearDown
]

{ #category : 'tests' }
SlangTypeInferenceOrderTest >> testChainedAssignmentAscending [

	self inferTypesDescending: false.
	self assert: (self typeOf: 'flag' in: #flagFromAChainedAssignment:) equals: 'int'
]

{ #category : 'tests' }
SlangTypeInferenceOrderTest >> testChainedAssignmentDescending [

	self inferTypesDescending: true.
	self assert: (self typeOf: 'flag' in: #flagFromAChainedAssignment:) equals: 'int'
]

{ #category : 'tests' }
SlangTypeInferenceOrderTest >> testConditionalAscending [

	self inferTypesDescending: false.
	self assert: (self typeOf: 'result' in: #conditionalOfACallee:) equals: 'usqInt'.
	self assert: (ccg methodNamed: #conditionalOfACallee:) returnType equals: #usqInt
]

{ #category : 'tests' }
SlangTypeInferenceOrderTest >> testConditionalDescending [

	self inferTypesDescending: true.
	self assert: (self typeOf: 'result' in: #conditionalOfACallee:) equals: 'usqInt'.
	self assert: (ccg methodNamed: #conditionalOfACallee:) returnType equals: #usqInt
]

{ #category : 'tests' }
SlangTypeInferenceOrderTest >> testMixedReturnsAscending [

	self inferTypesDescending: false.
	self assert: (ccg methodNamed: #mixedReturns:) returnType equals: #sqInt
]

{ #category : 'tests' }
SlangTypeInferenceOrderTest >> testMixedReturnsDescending [

	self inferTypesDescending: true.
	self assert: (ccg methodNamed: #mixedReturns:) returnType equals: #sqInt
]

{ #category : 'accessing' }
SlangTypeInferenceOrderTest >> typeOf: aVariableName in: aSelector [

	| tMethod |
	tMethod := ccg methodNamed: aSelector.
	^ (ccg
		   extractTypeFor: aVariableName
		   fromDeclaration: (tMethod declarations at: aVariableName)) asString
]
