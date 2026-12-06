"
I check that the returns of the methods of a code generator agree with their return types, once SlangTyper has typed them, and report the methods whose returns Slang translates silently into something else.  SlangTyper records the returns of each method before it transforms them (TMethod>>#transformReturns) and asks me to check them after its last pass (SlangTyper>>#inferTypesForImplicitlyTypedVariablesAndMethods).

Slang takes the return type of a method from <returnTypeC:> (or the other declarations), else infers it from the returns (SlangTyper: the integer types are harmonized and, in plugins, a method with any void return is void, see VMPluginCodeGenerator>>#harmonizeReturnTypesIn:), else gives it the default type (sqInt, or the class's implicitReturnTypeFor:).  A declared type is never compared with the returns.  Then the C has:
- in a void method, ""expr; return;"" for ^expr (a constant or a variable is dropped);
- in a sqInt method outside struct classes, ""return 0"" for ^self;
- NULL (null in the VM), that is 0, for nil, and for the missing branch of ^c ifTrue: [x];
- a final ""return 0"" in a non-void method that does not end with a return.
Hence the categories of mismatch, each about a return of a method of type T (each branch of a conditional in a return counts as one: ifTrue:ifFalse: and its kin, one-armed ifTrue:, ifFalse:, ifNotNil: and ifNil:, cppIf:ifTrue:(ifFalse:), caseOf: and caseOf:otherwise:):
- #valueInVoid: T is void and the return is a constant other than nil, a variable other than self, an operator or a struct field: C drops it (^self foo, a call, means self foo. ^self, and is not reported);
- #selfAsZero: T is sqInt, the method returns a value elsewhere, and this return is ^self: C returns 0;
- #selfAsValue: T is neither void nor sqInt, the method is not in a struct class, and the return is ^self: C returns self;
- #nilAsZero: T is an integer or floating-point type, the method returns something else elsewhere, and this return is nil: C returns 0, which is right only where the callers test 0 (isNil, ifNil:...), not the nil object;
- #voidAsValue: T is not void and the return is a call of a void function;
- #pointerAsInteger: T is an integer type and the return is a pointer;
- #integerAsPointer: T is a pointer type and the return is an integer other than 0 (nil and 0 are NULL);
- #floatAsInteger: T is an integer type and the return is a float: C truncates it;
- #fallsOffEnd: T is not void, the method returns a value and can reach its end (not after a return on every path, an endless loop or error:): C returns 0 there.
A cast (cCoerce:to:, cCoerceSimple:to:) gives a return the type it names.  Mismatches between two integer types (sqInt, usqInt, int, sqLong...) or two pointer types are not reported (the C compiler sees the latter).  The primitives (their values are ignored and their C types set later: a method without arguments whose selector starts with primitive and that is in the interpreter's primitive table, PrimitiveTable of the code generator's vmClass, or exported, as a plugin's primitives are), the struct accessors (typed from their fields) and the macros are not checked; the other methods whose selector starts with primitive (primitiveFailFor:, primitiveIndexOf:...) are.

#selfAsZero, #nilAsZero and #fallsOffEnd matter only where a caller uses the value, so they are reported only for the methods whose value is used: sent in an expression (not as a statement) by a method of the code generator, returned by such a method, or called from outside (an API or exported method, or a selector named as a literal, as a function pointer is), except the primitives.

I report each such method once per code generator, in the generation log (the code generator's logger): its class, selector and return type, then each return at fault.  A method accepts a category it intends with the pragma <returnMismatch: #category because: 'why'>, which the translation ignores.  The reports are warnings; they become an error, SlangReturnTypeMismatchError signalled after the report, when SlangReturnTypeChecker class>>#mismatchesAreErrors: is set to true, or when it is left nil (the default) and the environment variable SLANG_RETURN_MISMATCH_ERRORS is 1.  The check only reads the methods: it does not change the generated C.
"
Class {
	#name : 'SlangReturnTypeChecker',
	#superclass : 'Object',
	#instVars : [
		'codeGenerator',
		'records',
		'mismatches',
		'usedSelectors',
		'implicitNils',
		'primitiveSelectors'
	],
	#classVars : [
		'MismatchesAreErrors'
	],
	#category : 'Slang-TypeInference',
	#package : 'Slang',
	#tag : 'TypeInference'
}

{ #category : 'accessing' }
SlangReturnTypeChecker class >> explanationOf: aCategory [

	^ aCategory caseOf: {
		  [ #valueInVoid ] -> [ 'the method is void: C drops the value' ].
		  [ #selfAsZero ] -> [ 'C returns 0' ].
		  [ #selfAsValue ] -> [ 'C returns self' ].
		  [ #nilAsZero ] -> [ 'C returns 0, not the nil object' ].
		  [ #voidAsValue ] -> [ 'C returns the result of a void function' ].
		  [ #pointerAsInteger ] -> [ 'C converts a pointer to an integer' ].
		  [ #integerAsPointer ] -> [ 'C converts an integer to a pointer' ].
		  [ #floatAsInteger ] -> [ 'C truncates a float to an integer' ].
		  [ #fallsOffEnd ] -> [ 'C returns 0 at the end' ] }
]

{ #category : 'settings' }
SlangReturnTypeChecker class >> mismatchesAreErrors [
	"Answer if a code generator signals SlangReturnTypeMismatchError after reporting return type
	 mismatches.  Unless set (mismatchesAreErrors:), only if the environment variable
	 SLANG_RETURN_MISMATCH_ERRORS is 1."

	^ MismatchesAreErrors ifNil: [
		  ([ OSEnvironment current at: 'SLANG_RETURN_MISMATCH_ERRORS' ifAbsent: [ nil ] ]
			   on: Error
			   do: [ :e | e return: nil ]) = '1' ]
]

{ #category : 'settings' }
SlangReturnTypeChecker class >> mismatchesAreErrors: aBooleanOrNil [
	"true: return type mismatches are errors; false: warnings; nil: as the environment variable
	 SLANG_RETURN_MISMATCH_ERRORS says (1: errors)."

	MismatchesAreErrors := aBooleanOrNil
]

{ #category : 'instance creation' }
SlangReturnTypeChecker class >> on: aCCodeGenerator [

	^ self new
		  codeGenerator: aCCodeGenerator;
		  yourself
]

{ #category : 'private' }
SlangReturnTypeChecker >> addImplicitNilTo: leaves [
	"The nil that a one-armed conditional answers when its branch is not taken"

	| implicitNil |
	implicitNil := TConstantNode value: nil.
	implicitNils ifNil: [ implicitNils := IdentitySet new ].
	implicitNils add: implicitNil.
	leaves add: implicitNil
]

{ #category : 'private' }
SlangReturnTypeChecker >> addLeavesOf: aNode to: leaves [
	"Add to leaves the expressions whose values aNode, the expression of a return, returns: the
	 last statement of a sequence, each branch of a conditional (and nil for the missing branch
	 of ifTrue:, ifFalse: or ifNotNil:, the receiver for the missing one of ifNil:), each case of
	 caseOf: and caseOf:otherwise: and its otherwise, the branches of cppIf:ifTrue:(ifFalse:).
	 A return nested in aNode is a return of its own."

	| expr |
	expr := aNode.
	[ expr isStatementList ] whileTrue: [
		expr statements isEmpty ifTrue: [ ^ self ].
		expr := expr lastNonCommentStatement ifNil: [ ^ self ] ].
	expr isReturn ifTrue: [ ^ self ].
	expr isCaseStmt ifTrue: [
		expr cases do: [ :branch | self addLeavesOf: branch to: leaves ].
		^ self ].
	expr isSend ifFalse: [ ^ leaves add: expr ].
	(#( ifTrue: ifFalse: #ifTrue:ifFalse: #ifFalse:ifTrue: #ifNil:ifNotNil: #ifNotNil:ifNil: )
		 includes: expr selector) ifTrue: [
		expr arguments do: [ :branch | self addLeavesOf: branch to: leaves ].
		"^c ifTrue: [x] answers nil when c is false"
		expr arguments size = 1 ifTrue: [ self addImplicitNilTo: leaves ].
		^ self ].
	expr selector == #ifNotNil: ifTrue: [
		self addLeavesOf: expr arguments first to: leaves.
		self addImplicitNilTo: leaves.
		^ self ].
	expr selector == #ifNil: ifTrue: [
		"x ifNil: [y] answers x when it is not nil"
		self addLeavesOf: expr arguments first to: leaves.
		self addLeavesOf: expr receiver to: leaves.
		^ self ].
	(#( #cppIf:ifTrue:ifFalse: #cppIf:ifTrue: ) includes: expr selector) ifTrue: [
		expr arguments allButFirst do: [ :branch | self addLeavesOf: branch to: leaves ].
		^ self ].
	((#( caseOf: #caseOf:otherwise: ) includes: expr selector) and: [
		 expr arguments first isKindOf: TBraceCaseNode ]) ifTrue: [
		expr arguments first cases do: [ :branch | self addLeavesOf: branch to: leaves ].
		expr arguments size > 1 ifTrue: [ self addLeavesOf: expr arguments last to: leaves ].
		^ self ].
	leaves add: expr
]

{ #category : 'checking' }
SlangReturnTypeChecker >> categoryOf: leaf in: aTMethod kind: kind returns: returned [
	"Answer the category of mismatch of a return of leaf in aTMethod, whose return type is of
	 kind (see kindOfType:), or nil if it agrees with the type (see the class comment).
	 returned tells what the returns of aTMethod return (see returnedBy:in:)."

	| type leafKind |
	(self isSelf: leaf) ifTrue: [
		kind == #void ifTrue: [ ^ nil ].
		(self isStructMethod: aTMethod) ifTrue: [ ^ nil ].
		aTMethod returnType = #sqInt ifFalse: [ ^ #selfAsValue ].
		^ (returned == #value and: [ self isValueUsed: aTMethod ])
			  ifTrue: [ #selfAsZero ]
			  ifFalse: [ nil ] ].
	(self isNil: leaf) ifTrue: [
		^ ((#( integral float ) includes: kind) and: [
			   returned ~~ #none and: [ self isValueUsed: aTMethod ] ])
			  ifTrue: [ #nilAsZero ]
			  ifFalse: [ nil ] ].
	kind == #void ifTrue: [
		^ (self isValue: leaf)
			  ifTrue: [ #valueInVoid ]
			  ifFalse: [ nil ] ].
	type := self typeOf: leaf in: aTMethod.
	type = #void ifTrue: [ ^ #voidAsValue ].
	type ifNil: [ ^ nil ].
	leafKind := self kindOfType: type.
	(kind == #integral and: [ leafKind == #pointer ]) ifTrue: [ ^ #pointerAsInteger ].
	(kind == #integral and: [ leafKind == #float ]) ifTrue: [ ^ #floatAsInteger ].
	(kind == #pointer and: [
		 leafKind == #integral and: [
			 (leaf isConstant and: [ leaf value = 0 ]) not ] ]) ifTrue: [
		^ #integerAsPointer ].
	^ nil
]

{ #category : 'checking' }
SlangReturnTypeChecker >> check [
	"Check the methods recorded by recordReturnsOf:, report the mismatches in the log and, if
	 they are errors (see SlangReturnTypeChecker class>>#mismatchesAreErrors), signal
	 SlangReturnTypeMismatchError.  Answer the mismatches, a sorted collection of associations
	 aTMethod -> {{category. leaf}...}."

	| sorted |
	mismatches := OrderedCollection new.
	records ifNil: [ ^ mismatches ].
	self collectUsedSelectors.
	records keysAndValuesDo: [ :method :record |
		(self mismatchesOf: method record: record) ifNotEmpty: [ :found |
			mismatches add: method -> found ] ].
	sorted := mismatches asSortedCollection: [ :a :b |
		          (self nameOf: a key) <= (self nameOf: b key) ].
	mismatches := sorted asOrderedCollection.
	mismatches do: [ :each | self report: each ].
	(mismatches notEmpty and: [ self class mismatchesAreErrors ]) ifTrue: [
		SlangReturnTypeMismatchError signal:
			mismatches size printString , ' method(s) with return type mismatches: '
			, ((mismatches collect: [ :each | self nameOf: each key ]) joinUsing: ', ') ].
	^ mismatches
]

{ #category : 'accessing' }
SlangReturnTypeChecker >> codeGenerator: aCCodeGenerator [

	codeGenerator := aCCodeGenerator
]

{ #category : 'checking' }
SlangReturnTypeChecker >> isNil: leaf [

	^ leaf isConstant and: [ leaf value isNil ]
]

{ #category : 'checking' }
SlangReturnTypeChecker >> isSelf: leaf [

	"self_in_<selector> is self in a method of a struct class (see TSendNode>>#isSelfReference:in:)"

	^ leaf isVariable and: [
		  leaf name = 'self' or: [ leaf name beginsWith: 'self_in_' ] ]
]

{ #category : 'checking' }
SlangReturnTypeChecker >> isStructMethod: aTMethod [
	"In a struct class ^self may mean the struct (see TMethod>>#asCASTInlinedIn:)."

	| class |
	class := aTMethod definingClass.
	^ (class isNil or: [ (class inheritsFrom: SlangClass) not ]) not and: [
		  class isStructClass ]
]

{ #category : 'checking' }
SlangReturnTypeChecker >> kindOfType: aCType [
	"Answer #void, #pointer, #float, #integral, or #other (a function pointer, a struct...)."

	| type |
	aCType ifNil: [ ^ #other ].
	type := aCType asString trimBoth.
	type = 'void' ifTrue: [ ^ #void ].
	type isEmpty ifTrue: [ ^ #other ].
	type last == $* ifTrue: [ ^ #pointer ].
	(codeGenerator isFloatingPointCType: type) ifTrue: [ ^ #float ].
	((codeGenerator isIntegralCType: type) or: [
		 #( 'int8_t' 'uint8_t' 'int16_t' 'uint16_t' 'int32_t' 'uint32_t' 'int64_t'
		    'uint64_t' 'intptr_t' 'uintptr_t' 'ssize_t' 'unsigned' 'signed' 'long int'
		    'unsigned long int' 'usqLong' ) includes: type ]) ifTrue: [ ^ #integral ].
	^ #other
]

{ #category : 'checking' }
SlangReturnTypeChecker >> mismatchesOf: aTMethod record: record [
	"Answer the mismatches of the returns of aTMethod, recorded as {leaves. endsWithReturn}, as
	 a collection of {category. leaf}, without the categories that aTMethod accepts."

	| kind leaves returned found accepted |
	(self isChecked: aTMethod) ifFalse: [ ^ #(  ) ].
	leaves := record first.
	kind := self kindOfType: aTMethod returnType.
	returned := self returnedBy: leaves in: aTMethod.
	found := OrderedCollection new.
	leaves do: [ :leaf |
		(self categoryOf: leaf in: aTMethod kind: kind returns: returned) ifNotNil: [
			:category | found add: { category. leaf } ] ].
	(kind ~~ #void and: [
		 returned == #value and: [
			 record second not and: [ self isValueUsed: aTMethod ] ] ]) ifTrue: [
		found add: { #fallsOffEnd. nil } ].
	accepted := (aTMethod properties pragmas
		             select: [ :pragma | pragma selector == #returnMismatch:because: ])
		            collect: [ :pragma | pragma arguments first asSymbol ].
	^ found reject: [ :each | accepted includes: each first ]
]

{ #category : 'checking' }
SlangReturnTypeChecker >> returnedBy: leaves in: aTMethod [
	"Answer what the returns of aTMethod return, other than self and nil: #value if any returns
	 a value (see isValue:), else #call if any returns the result of a call that is not void,
	 else #none (aTMethod is a procedure, or returns only nil: all its returns answer 0 in C)."

	| others |
	others := leaves reject: [ :leaf | (self isSelf: leaf) or: [ self isNil: leaf ] ].
	(others anySatisfy: [ :leaf | self isValue: leaf ]) ifTrue: [ ^ #value ].
	(others anySatisfy: [ :leaf | (self typeOf: leaf in: aTMethod) ~= #void ]) ifTrue: [
		^ #call ].
	^ #none
]

{ #category : 'accessing' }
SlangReturnTypeChecker >> mismatches [
	"The result of check."

	^ mismatches
]

{ #category : 'private' }
SlangReturnTypeChecker >> nameOf: aTMethod [

	^ (aTMethod definingClass ifNil: [ '?' ] ifNotNil: [ :class | class name ]) , '>>#'
	  , aTMethod selector
]

{ #category : 'checking' }
SlangReturnTypeChecker >> recordReturnsOf: aTMethod [
	"Record the expressions that the returns of aTMethod return, before SlangTyper transforms
	 them (TMethod>>#transformReturns), and whether aTMethod ends with a return."

	| leaves |
	records ifNil: [ records := IdentityDictionary new ].
	leaves := OrderedCollection new.
	aTMethod parseTree nodesDo: [ :node |
		node isReturn ifTrue: [ self addLeavesOf: node expression to: leaves ] ].
	records at: aTMethod put: { leaves. (self fallsThrough: aTMethod parseTree) not }
]

{ #category : 'reporting' }
SlangReturnTypeChecker >> report: anAssociation [

	| method logger |
	method := anAssociation key.
	logger := codeGenerator logger.
	(logger notNil and: [ logger respondsTo: #show: ]) ifFalse: [ logger := Transcript ].
	logger
		show: 'return type mismatch: ' , (self nameOf: method) , ' returns '
			, method returnType asString , ((method properties pragmas anySatisfy: [ :pragma |
					  pragma selector == #returnTypeC: ])
					 ifTrue: [ ' (declared)' ]
					 ifFalse: [ ' (inferred)' ]);
		cr.
	anAssociation value do: [ :each |
		logger
			tab;
			show: each first , ': '
				, (each second
						 ifNil: [ '(end of the method)' ]
						 ifNotNil: [ :leaf |
							 (implicitNils notNil and: [ implicitNils includes: leaf ])
								 ifTrue: [ '^ c ifTrue: [...] or ^ c ifFalse: [...] (nil otherwise)' ]
								 ifFalse: [ '^ ' , (self shortPrintOf: leaf) ] ]) , ' -- '
				, (self class explanationOf: each first);
			cr ].
	logger flush
]

{ #category : 'private' }
SlangReturnTypeChecker >> shortPrintOf: aNode [

	| string |
	string := ([ aNode printString ]
		           on: Error
		           do: [ :e | e return: aNode class name ]) substrings joinUsing: ' '.
	string := string
		          copyWithRegex: 'a TVariableNode\([^)]*\)'
		          matchesTranslatedUsing: [ :each | (each allButFirst: 16) allButLast ].
	^ string size > 72
		  ifTrue: [ (string first: 69) , '...' ]
		  ifFalse: [ string ]
]

{ #category : 'checking' }
SlangReturnTypeChecker >> typeOf: leaf in: aTMethod [
	"Answer the C type of leaf, or nil if unknown."

	^ codeGenerator pushScope: aTMethod while: [
		  [ leaf typeOrNilFrom: codeGenerator in: aTMethod ]
			  on: Error
			  do: [ :e | e return: nil ] ]
]

{ #category : 'value uses' }
SlangReturnTypeChecker >> collectUsedSelectors [
	"Compute usedSelectors, the selectors of the methods whose values are used (see the class
	 comment): one walk of each method, then the returns of the used methods, to a fixed point."

	| direct tails toVisit |
	direct := Set new.
	tails := Dictionary new.
	codeGenerator methods do: [ :m |
		self noteUsesIn: m parseTree as: false into: direct.
		(m isAPIMethod or: [ m export == true ]) ifTrue: [ direct add: m selector ].
		m returnType = #void ifFalse: [
			(records at: m ifAbsent: [ nil ]) ifNotNil: [ :record |
				tails
					at: m selector
					put: ((record first select: [ :leaf | leaf isSend ]) collect: [ :leaf |
							  leaf selector ]) ] ] ].
	usedSelectors := Set new.
	toVisit := OrderedCollection withAll: (direct reject: [ :selector |
			            (codeGenerator methodNamed: selector)
				            ifNil: [ false ]
				            ifNotNil: [ :method | self isPrimitive: method ] ]).
	[ toVisit isEmpty ] whileFalse: [
		| selector |
		selector := toVisit removeLast.
		(usedSelectors includes: selector) ifFalse: [
			usedSelectors add: selector.
			toVisit addAll: (tails at: selector ifAbsent: [ #(  ) ]) ] ]
]

{ #category : 'checking' }
SlangReturnTypeChecker >> isValue: leaf [
	"Answer if leaf is a value that a void method drops without effect: a constant, a variable,
	 an operator or a struct field.  A call (of a method, a function, a struct setter, a block)
	 is a statement whose result is dropped, as ^self foo means self foo. ^self."

	leaf isConstant ifTrue: [ ^ true ].
	leaf isVariable ifTrue: [ ^ true ].
	leaf isSend ifFalse: [ ^ false ].
	leaf selector isBinary ifTrue: [ ^ true ].
	(#( bitAnd: bitOr: bitXor: bitShift: bitClear: bitInvert32 bitInvert64 not and: or:
	    at: asInteger asUnsignedInteger asVoidPointer #cCoerce:to: #cCoerceSimple:to:
	    addressOf: ) includes: leaf selector) ifTrue: [ ^ true ].
	^ leaf selector numArgs = 0 and: [ codeGenerator isStructSend: leaf ]
]

{ #category : 'value uses' }
SlangReturnTypeChecker >> isValueUsed: aTMethod [

	^ usedSelectors isNil or: [ usedSelectors includes: aTMethod selector ]
]

{ #category : 'value uses' }
SlangReturnTypeChecker >> noteUsesIn: aNode as: use into: direct [
	"Add to direct the selectors of the sends whose values aNode uses.  use is true if the value
	 of aNode is used, false if it is a statement, #return if it is (part of) the expression of a
	 return: the use of a send returned depends on the use of the method (collectUsedSelectors).
	 Selectors named as literals are used (function pointers, perform:)."

	| loops |
	aNode ifNil: [ ^ self ].
	aNode isConstant ifTrue: [
		aNode value isSymbol ifTrue: [ direct add: aNode value ].
		^ self ].
	aNode isStatementList ifTrue: [
		aNode statements doWithIndex: [ :statement :index |
			self
				noteUsesIn: statement
				as: (index = aNode statements size
						 ifTrue: [ use ]
						 ifFalse: [ false ])
				into: direct ].
		^ self ].
	aNode isReturn ifTrue: [
		^ self noteUsesIn: aNode expression as: #return into: direct ].
	aNode isAssignment ifTrue: [
		^ self noteUsesIn: aNode expression as: true into: direct ].
	aNode isSend ifFalse: [
		aNode children do: [ :child | self noteUsesIn: child as: true into: direct ].
		^ self ].
	use == true ifTrue: [ direct add: aNode selector ].
	(#( ifTrue: ifFalse: #ifTrue:ifFalse: #ifFalse:ifTrue: ifNil: ifNotNil: #ifNil:ifNotNil:
	    #ifNotNil:ifNil: ) includes: aNode selector) ifTrue: [
		self noteUsesIn: aNode receiver as: true into: direct.
		aNode arguments do: [ :branch |
			self
				noteUsesIn: branch
				as: (branch isStatementList
						 ifTrue: [ use ]
						 ifFalse: [ true ])
				into: direct ].
		^ self ].
	loops := #( whileTrue: whileFalse: whileTrue whileFalse repeat #to:do: #to:by:do:
	            timesRepeat: ).
	aNode children doWithIndex: [ :child :index |
		self
			noteUsesIn: child
			as: ((child isStatementList and: [ (loops includes: aNode selector) ])
					 ifTrue: [
						 index = 1 and: [
							 #( whileTrue: whileFalse: whileTrue whileFalse ) includes:
								 aNode selector ] ]
					 ifFalse: [ true ])
			into: direct ]
]

{ #category : 'checking' }
SlangReturnTypeChecker >> fallsThrough: aNode [
	"Answer if the execution of aNode, a statement, can go on after it: it does not end with a
	 return (on every path), an endless loop or a call that does not return (error:...).
	 A send to super is already its method's body, a statement list."

	| statement |
	aNode isReturn ifTrue: [ ^ false ].
	aNode isCaseStmt ifTrue: [
		^ aNode cases anySatisfy: [ :branch | self fallsThrough: branch ] ].
	aNode isStatementList ifTrue: [
		aNode statements isEmpty ifTrue: [ ^ true ].
		statement := aNode lastNonCommentStatement.
		^ statement isNil or: [ self fallsThrough: statement ] ].
	aNode isSend ifFalse: [ ^ true ].
	(#( #ifTrue:ifFalse: #ifFalse:ifTrue: #ifNil:ifNotNil: #ifNotNil:ifNil: ) includes:
		 aNode selector) ifTrue: [
		^ aNode arguments anySatisfy: [ :branch | self fallsThrough: branch ] ].
	aNode selector == #cppIf:ifTrue:ifFalse: ifTrue: [
		^ aNode arguments allButFirst anySatisfy: [ :branch | self fallsThrough: branch ] ].
	"a caseOf: without otherwise has no way past its cases: C's default case calls error"
	((#( caseOf: #caseOf:otherwise: ) includes: aNode selector) and: [
		 aNode arguments first isKindOf: TBraceCaseNode ]) ifTrue: [
		^ (aNode arguments first cases anySatisfy: [ :branch | self fallsThrough: branch ])
			  or: [ aNode arguments size > 1 and: [ self fallsThrough: aNode arguments last ] ] ].
	(#( #cCode: #cCode:inSmalltalk: ) includes: aNode selector) ifTrue: [
		^ aNode arguments first isStatementList not or: [
			  self fallsThrough: aNode arguments first ] ].
	aNode selector == #repeat ifTrue: [ ^ false ].
	(#( whileTrue whileTrue: ) includes: aNode selector) ifTrue: [
		^ (self isTrue: aNode receiver) not ].
	^ (#( error: unreachable halt halt: shouldNotImplement shouldBeImplemented
	      subclassResponsibility ) includes: aNode selector) not
]

{ #category : 'checking' }
SlangReturnTypeChecker >> isChecked: aTMethod [
	"The primitives (their values are ignored, their C type is set later; see isPrimitive:), the
	 struct accessors (typed from their fields) and the macros (not translated) are not checked."

	^ (self isPrimitive: aTMethod) not and: [
		  aTMethod isStructAccessor not and: [ aTMethod definedAsMacro not ] ]
]

{ #category : 'checking' }
SlangReturnTypeChecker >> isPrimitive: aTMethod [
	"A primitive: a method without arguments whose selector starts with primitive, and which is in
	 the interpreter's primitive table or exported (a plugin's primitives are); not a helper that
	 only has such a name (primitiveFailFor:, primitiveIndexOf:...)"

	(aTMethod selector beginsWith: 'primitive') ifFalse: [ ^ false ].
	aTMethod args isEmpty ifFalse: [ ^ false ].
	aTMethod export == true ifTrue: [ ^ true ].
	^ self primitiveSelectors includes: aTMethod selector
]

{ #category : 'checking' }
SlangReturnTypeChecker >> primitiveSelectors [
	"The selectors of the interpreter's primitive table (the class variable PrimitiveTable of the
	 code generator's vmClass), none for a code generator without one"

	primitiveSelectors ifNotNil: [ ^ primitiveSelectors ].
	primitiveSelectors := Set new.
	((codeGenerator respondsTo: #vmClass) and: [ codeGenerator vmClass notNil ]) ifTrue: [
		(codeGenerator vmClass bindingOf: #PrimitiveTable) ifNotNil: [ :binding |
			binding value ifNotNil: [ :table |
				table do: [ :each | each isSymbol ifTrue: [ primitiveSelectors add: each ] ] ] ] ].
	^ primitiveSelectors
]

{ #category : 'checking' }
SlangReturnTypeChecker >> isTrue: aNode [
	"Answer if aNode, the receiver block of a whileTrue loop, always answers true."

	| last |
	last := aNode.
	[ last isStatementList ] whileTrue: [
		last statements isEmpty ifTrue: [ ^ false ].
		last := last lastNonCommentStatement ifNil: [ ^ false ] ].
	^ last isConstant and: [ last value == true ]
]
