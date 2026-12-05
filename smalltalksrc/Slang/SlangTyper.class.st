Class {
	#name : 'SlangTyper',
	#superclass : 'Object',
	#instVars : [
		'codeGenerator',
		'stopOnErrors',
		'returnTypeChecker'
	],
	#category : 'Slang-TypeInference',
	#package : 'Slang',
	#tag : 'TypeInference'
}

{ #category : 'instance creation' }
SlangTyper class >> on: aCCodeGenerator [ 
	
	^ self new
		codeGenerator: aCCodeGenerator;
		yourself
]

{ #category : 'type inference' }
SlangTyper >> addTypesFor: node inMethod: method to: typeSet [

	"Add the value types for the node to typeSet.
	 Answer if any type was derived from an as-yet-untyped method or variable, which allows us to abort
	 inferReturnTypeFromReturnsIn: if the return type depends on a yet-to-be-typed method or variable."

	| expr |
	expr := node.
	[ expr isAssignment or: [ expr isStatementList ] ] whileTrue: [ 
		expr isAssignment ifTrue: [ expr := expr variable ].
		expr isStatementList ifTrue: [ expr := expr statements last ] ].
	expr isSend ifTrue: [ 
		(#( ifTrue: ifFalse: #ifTrue:ifFalse: #ifFalse:ifTrue: ) includes:
			 expr selector) ifTrue: [ 
			^ expr arguments inject: false into: [ :asYetUntyped :block | 
				  asYetUntyped
				  | (self addTypesFor: block inMethod: method to: typeSet) ] ].
		"While types are inferred, a type yet to be inferred (of a method, or of a local typed
		 from one) is not known yet: wait for it (see CCodeGenerator>>type:ifAsYetUntyped:)."
		(codeGenerator
			 type: [ codeGenerator returnTypeForSend: expr in: method ifNil: nil ]
			 ifAsYetUntyped: [ ^ true ]
			 includingLocals: true)
			ifNil: [ 
				^ ((codeGenerator methodNamed: expr selector) notNil and: [ 
					  expr selector ~~ method selector ]) or: [
					  codeGenerator isAsYetUntyped: expr in: method includingLocals: true ] ]
			ifNotNil: [ :type | 
				typeSet add: type.
				^ false ] ].
	expr isVariable ifTrue: [ 
		(codeGenerator typeOfVariable: expr name)
			ifNotNil: [ :type | typeSet add: type ]
			ifNil: [ 
				(typeSet add: (expr name = 'self'
						  ifTrue: [ #void ]
						  ifFalse: [ expr typeFrom: codeGenerator in: method ]))
				== #sqInt ifTrue: [ ^ true ] ] ].
	expr isConstant ifTrue: [ 
		(expr value isInteger and: [ expr value >= 0 ])
			ifTrue: [ typeSet add: expr value ]
			ifFalse: [ 
				(expr typeOrNilFrom: codeGenerator in: method) ifNotNil: [ :type | 
					typeSet add: type ] ] "cannot determine if signed or unsigned yet..." ].
	^ false
]

{ #category : 'accessing' }
SlangTyper >> codeGenerator [
	^ codeGenerator
]

{ #category : 'accessing' }
SlangTyper >> codeGenerator: aCCodeGenerator [ 
	codeGenerator := aCCodeGenerator
]

{ #category : 'type inference' }
SlangTyper >> giveUpStuckMethodsIn: allMethods [
	"A pass of the fixed-point iteration inferred no return type.  Stop waiting for the untyped
	 methods that wait for no other untyped method, or only for untyped methods that wait for
	 them in turn (a cycle): their return types cannot be inferred (they get the default type at
	 the end), so their uses take the default type, as they did before
	 CCodeGenerator>>type:ifAsYetUntyped:, and the methods waiting for them can go on.  Answer
	 if there were any.  Which methods these are does not depend on the order of allMethods."

	| untyped waits reach stuck |
	untyped := IdentitySet withAll: (allMethods select: [ :m |
			            m returnType isNil and: [
				            (codeGenerator isUninferableMethod: m) not ] ]).
	untyped isEmpty ifTrue: [ ^ false ].
	waits := IdentityDictionary new.
	untyped do: [ :m |
		waits at: m put: (self untypedMethodsSentBy: m among: untyped) ].
	reach := IdentityDictionary new.
	untyped do: [ :m |
		| reached toVisit |
		reached := IdentitySet new.
		toVisit := OrderedCollection withAll: (waits at: m).
		[ toVisit isEmpty ] whileFalse: [
			| next |
			next := toVisit removeFirst.
			(reached includes: next) ifFalse: [
				reached add: next.
				toVisit addAll: (waits at: next) ] ].
		reach at: m put: reached ].
	stuck := untyped select: [ :m |
		         (reach at: m) allSatisfy: [ :other |
			         (reach at: other) includes: m ] ].
	codeGenerator addUninferableMethods: stuck.
	^ stuck notEmpty
]

{ #category : 'type inference' }
SlangTyper >> inferReturnTypeFromReturnsOf: aMethod [
	"Attempt to infer the return type of the receiver from returns in the parse tree."

	(self returnTypeInferredFor: aMethod) ifNotNil: [ :type |
		aMethod returnType: type ]
]

{ #category : 'type inference' }
SlangTyper >> inferReturnTypeOf: aMethod [
	"Attempt to infer the return type of the receiver and answer if it changed."

	| existingReturnType |
	existingReturnType := aMethod returnType.
	self inferReturnTypeFromReturnsOf: aMethod.
	^existingReturnType ~= aMethod returnType
]

{ #category : 'type inference' }
SlangTyper >> inferTypes [
	| typeConflicts |
	typeConflicts := OrderedCollection new.
	[ self inferTypesForImplicitlyTypedVariablesAndMethods ]
		on: Notification
		do: [ :n | 
			typeConflicts add: n copy freeze.
			n resume ].
	(stopOnErrors and: [ typeConflicts isNotEmpty ]) ifTrue: [ Error signal: 'there were type errors' ]
]

{ #category : 'type inference' }
SlangTyper >> inferTypesForImplicitlyTypedVariablesAndMethods [
	"Infer the return tupe and the types of untyped variables.
	 As far as variables go, for now we try only to infer variables
	 assigned the result of #longLongAt:, but much more could be
	 done here."

	"Iterate over all methods, inferring #void return types, until we reach a fixed point."

	| allMethods |
	allMethods := self methodsToType.
	"Make an initial pass to assign the return types of all simple methods that return constants,
	 or those that have explicit return types."
	allMethods do: [ :m |
		m removeFinalSelfReturnIn: codeGenerator. "must precede recordDeclarationsIn: because it may set returnType"
		m recordDeclarationsIn: codeGenerator.
		(m returnType isNil and: [ m isReturnConstant ]) ifTrue: [
			self inferReturnTypeOf: m ] ].

	"now iterate until we reach a fixed point.  The result must not depend on the order in which
	 allMethods enumerates the methods (with API methods it is a Set of TMethods, ordered by
	 their identity hashes, which change from run to run), or two generations of the same
	 sources differ.  Hence each pass reads only the return types known when it starts (the
	 ones it infers are set at its end) and, while iterating, a type yet to be inferred is
	 waited for, not replaced by the default type (see CCodeGenerator>>type:ifAsYetUntyped:).
	 When a pass infers nothing, the untyped methods that wait for no other method still to
	 be inferred stop being waited for (see giveUpStuckMethodsIn:): as before, their uses
	 then take the default type."
	codeGenerator inferringTypesDuring: [
		[
		| inferredReturnTypes |
		inferredReturnTypes := IdentityDictionary new.
		allMethods do: [ :m |
			self inferTypesForImplicitlyTypedVariablesIn: m.
			(self returnTypeInferredFor: m) ifNotNil: [ :type |
				inferredReturnTypes at: m put: type ] ].
		inferredReturnTypes keysAndValuesDo: [ :m :type | m returnType: type ].
		inferredReturnTypes notEmpty or: [
			self giveUpStuckMethodsIn: allMethods ] ] whileTrue ].

	"Record the returns before transformReturns changes them (see SlangReturnTypeChecker)"
	returnTypeChecker := SlangReturnTypeChecker on: codeGenerator.
	codeGenerator methods do: [ :m | returnTypeChecker recordReturnsOf: m ].

	"Type all as-yet-untyped methods as the default"
	codeGenerator methods do: [ :m |
		m returnType ifNil: [
			m returnType: (m returnsExpression
					 ifTrue: [ codeGenerator defaultType ]
					 ifFalse: [ codeGenerator implicitReturnTypeFor: m ]) ].
		m transformReturns ].

	"Make a final pass to type anything assigned from the default type"
	allMethods do: [ :m |
		self inferTypesForImplicitlyTypedVariablesIn: m ].

	"Report the returns that disagree with the return types (only reads the methods)"
	returnTypeChecker check
]

{ #category : 'type inference' }
SlangTyper >> inferTypesForImplicitlyTypedVariablesIn: aMethod [

	" Infer types for untyped variables from assignments and arithmetic uses "

	| alreadyExplicitlyTypedOrNotToBeTyped asYetUntyped mustBeSigned newDeclarations |
	codeGenerator maybeBreakForTestToInline: aMethod selector in: aMethod.

	alreadyExplicitlyTypedOrNotToBeTyped := aMethod declarations keys
		                                        asSet.
	asYetUntyped := aMethod allLocals copyWithoutAll:
		                alreadyExplicitlyTypedOrNotToBeTyped.
	mustBeSigned := Set new.
	newDeclarations := Dictionary new.

	aMethod parseTree nodesDo: [ :node | 
		| type var |
		"If there is something of the form i >= 0, then i should be signed, not unsigned."
		(node isSend and: [ 
			 (aMethod allLocals includes: (var := node receiver variableNameOrNil)) 
				 and: [ 
					 (#( <= < >= > ) includes: node selector) and: [ 
						 node arguments first isConstant and: [ 
							 node arguments first value = 0 ] ] ] ]) ifTrue: [ 
			mustBeSigned add: var ].

		"if an assignment to an untyped local of a known type, set the local's type to that type.
		 Only observe known sends (methods in the current set) and typed local variables."
		(node isAssignment and: [ 
			 (aMethod allLocals includes: (var := node variable name)) and: [ 
				 (alreadyExplicitlyTypedOrNotToBeTyped includes: var) not ] ]) 
			ifTrue: [ "don't be fooled by previously inferred types"
				| waitsForAType |
				waitsForAType := false.
				type := codeGenerator
					        type: [
						        self
							        tryExtractTypeFromAssignmentNode: node
							        inMethod: aMethod ]
					        ifAsYetUntyped: [
						        waitsForAType := true.
						        nil ].
				type
					ifNil: [ "Further, if the type derives from an as-yet-untyped method, we must defer."
						alreadyExplicitlyTypedOrNotToBeTyped add: var.
						(waitsForAType or: [
							 (node expression isSend and: [ 
								  (codeGenerator methodNamed: node expression selector) notNil ]) or: [
								 codeGenerator isAsYetUntyped: node expression in: aMethod ] ]) 
							ifTrue: [ newDeclarations removeKey: var ifAbsent: nil ] ]
					ifNotNil: [ "Merge simple types (but *don't* merge untyped vars); complex types must be defined by the programmer.""If untyped, then cannot type the variable yet. A subsequent assignment may assign a subtype of what this type ends up being"
						(codeGenerator isSimpleType: type) ifTrue: [ 
							(asYetUntyped includes: var)
								ifTrue: [ 
									newDeclarations at: var put: type , ' ' , var.
									asYetUntyped remove: var ]
								ifFalse: [ 
									self
										mergeTypeOf: var
										in: newDeclarations
										with: type
										method: aMethod ] ] ] ] ].


	mustBeSigned do: [ :var | 
		(newDeclarations at: var ifAbsent: nil) ifNotNil: [ :decl | 
			| type |
			type := codeGenerator extractTypeFor: var fromDeclaration: decl.
			type first == $u ifTrue: [ 
				newDeclarations
					at: var
					put: (self signedTypeForIntegralType: type) , ' ' , var ] ] ].
	newDeclarations keysAndValuesDo: [ :var :decl | 
		aMethod declarations at: var put: decl ]
]

{ #category : 'type inference' }
SlangTyper >> mergeTypeOf: var in: aDictionary with: newType method: tMethod [
	"var is a variable that has been assigned an expression of type  newType.
	 Either assign its type, if it is as yet untyped, or merge newType with its existing type.
	 N.B. We refuse to promote a variable that already has integral type to a floating point
	 type.  The existing plugins depend on this; one can always use an explicit type in future."

	| existingType mergedType |
	existingType := codeGenerator
		                extractTypeFor: var
		                fromDeclaration:
		                (aDictionary
			                 at: var
			                 ifAbsentPut: [ newType , ' ' , var ]).
	existingType ~= newType ifTrue: [
		((codeGenerator isPointerCType: existingType) or: [
			 codeGenerator isPointerCType: newType ])
			ifTrue: [
				existingType = #'void *' ifTrue: [ ^ newType ].
				newType = #'void *' ifTrue: [ ^ existingType ].
				codeGenerator logger show:
					'conflicting types ' , existingType , ' ' , newType , ' for '
					, var , ' in ' , tMethod selector.
				^ existingType ]
			ifFalse: [
				((codeGenerator isIntegralCType: existingType) and: [
					 codeGenerator isFloatingPointCType: newType ]) ifFalse: [
					mergedType := codeGenerator
						              promoteArithmeticTypes: existingType
						              and: newType.
					aDictionary at: var put: mergedType , ' ' , var ] ] ]
]

{ #category : 'type inference' }
SlangTyper >> methodsToType [
	"The methods whose return types and locals are inferred: the code generator's methods and
	 its API methods, in no particular order."

	^ codeGenerator apiMethods
		  ifNil: [ codeGenerator methods ]
		  ifNotNil: [
			  (Set withAll: codeGenerator methods)
				  addAll: codeGenerator apiMethods;
				  yourself ]
]

{ #category : 'type inference' }
SlangTyper >> returnTypeInferredFor: aMethod [
	"Answer the return type of aMethod inferred from the returns in its parse tree, or nil if
	 aMethod already has one or if it cannot be inferred yet."

	codeGenerator maybeBreakForTestToInline: aMethod selector in: aMethod.
	aMethod returnType ifNotNil: [ ^ nil ].
	^ codeGenerator pushScope: aMethod while: [
		  | hasReturn returnTypes |
		  hasReturn := false.
		  returnTypes := Set new.
		  aMethod parseTree nodesDo: [ :node |
			  node isReturn ifTrue: [
				  hasReturn := true.
				  "If we encounter a send of an as-yet-untyped method then abort,
					  retrying and computing the type when that method is fully typed."
				  (self
					   addTypesFor: node expression
					   inMethod: aMethod
					   to: returnTypes) ifTrue: [ ^ nil ] ] ].
		  returnTypes remove: #implicit ifAbsent: [  ].
		  returnTypes := codeGenerator harmonizeReturnTypesIn: returnTypes.
		  hasReturn
			  ifTrue: [
				  returnTypes size > 1 ifTrue: [
					  self throwConflictExceptionIn: aMethod with: returnTypes ].
				  returnTypes size = 1
					  ifTrue: [ returnTypes anyOne ]
					  ifFalse: [ nil ] ]
			  ifFalse: [ codeGenerator implicitReturnTypeFor: aMethod selector ] ]
]

{ #category : 'type inference' }
SlangTyper >> signedTypeForIntegralType: aCTypeString [
	(aCTypeString beginsWith: 'unsigned ') ifTrue:
		[^aCTypeString allButFirst: 8].
	
	(aCTypeString beginsWith: 'usq') ifTrue:
		[^aCTypeString allButFirst].

	aCTypeString = 'size_t' ifTrue: [^#usqIntptr_t].
	
	self error: 'unknown type'.
	^#long
]

{ #category : 'accessing' }
SlangTyper >> returnTypeMismatches [
	"The return type mismatches found by inferTypes (see SlangReturnTypeChecker>>#check)."

	^ returnTypeChecker ifNotNil: [ :checker | checker mismatches ]
]

{ #category : 'accessing' }
SlangTyper >> stopOnErrors [
	^ stopOnErrors
]

{ #category : 'accessing' }
SlangTyper >> stopOnErrors: anObject [
	stopOnErrors := anObject
]

{ #category : 'exceptions' }
SlangTyper >> throwConflictExceptionIn: aMethod with: returnTypes [

	SlangReturnTypeConflictException
		signalConflictIn: aMethod
		with: returnTypes
]

{ #category : 'type inference' }
SlangTyper >> tryExtractTypeFromAssignmentNode: node inMethod: aMethod [

	^ node expression isSend
		  ifTrue: [ 
			  codeGenerator
				  returnTypeForSend: node expression
				  in: aMethod
				  ifNil: nil ]
		  ifFalse: [ 
			  (node expression isAssignment
				   ifTrue: [ node expression variable ]
				   ifFalse: [ node expression ])
				  typeFrom: codeGenerator
				  in: aMethod ]
]

{ #category : 'type inference' }
SlangTyper >> untypedMethodsSentBy: aTMethod among: untypedMethods [
	"Answer the methods of untypedMethods, other than aTMethod, that aTMethod sends."

	| sent |
	sent := IdentitySet new.
	aTMethod parseTree nodesDo: [ :node |
		(node isSend and: [ node selector ~~ aTMethod selector ]) ifTrue: [
			(codeGenerator anyMethodNamed: node selector) ifNotNil: [ :method |
				(untypedMethods includes: method) ifTrue: [ sent add: method ] ] ] ].
	^ sent
]
