"
I check the descriptors of Cogit's primitive table, without running machine code.

Building the tables initializes Cogit for each ISA (initializeWithOptions:), which sets the class variables of many VMMaker classes (92 of them for IA32 in a fresh VMMaker image); setUp saves the class variables of every VMClass and of every SharedPool (CogAbstractRegisters, CogRTLOpcodes...) and tearDown puts them back, so that no later test or generation in the image starts from my IA32 setup.

A primitive that may call back into the image (a plugin primitive or an FFI callout running Smalltalk code before it returns) must be marked #maycallback, so that machine code calls it with cePrimReturnEnterCogCode as the return address: the callback may compact the code zone and move or free the method that called the primitive.
"
Class {
	#name : 'VMCogitPrimitiveTableTest',
	#superclass : 'TestCase',
	#instVars : [
		'savedClassVariables'
	],
	#category : 'VMMakerTests-JitTests',
	#package : 'VMMakerTests',
	#tag : 'JitTests'
}

{ #category : 'helpers' }
VMCogitPrimitiveTableTest >> primitiveTableFor: aMemoryManagerClass isa: anISA [

	StackToRegisterMappingCogit initializeWithOptions: (Cogit asOptionsDictionary: {
		#ISA. anISA.
		#COGVM. true.
		#bytecodeTableInitializer. #initializeBytecodeTableForSistaV1.
		#ObjectMemory. aMemoryManagerClass name }).
	^ StackToRegisterMappingCogit primitiveTable
]

{ #category : 'running' }
VMCogitPrimitiveTableTest >> setUp [

	super setUp.
	savedClassVariables := (VMClass withAllSubclasses , SharedPool allSubclasses) collect: [ :each |
		                       each -> (each classPool associations collect: [ :association | association key -> association value ]) ]
]

{ #category : 'running' }
VMCogitPrimitiveTableTest >> tearDown [

	savedClassVariables ifNotNil: [ :saved |
		saved do: [ :each |
			each value do: [ :association | each key classPool at: association key put: association value ] ] ].
	super tearDown
]

{ #category : 'tests' }
VMCogitPrimitiveTableTest >> testPrimitivesThatRunAPluginPrimitiveOrACalloutMayCallBack [
	"117 primitiveExternalCall and 120 primitiveCalloutToFFI call out themselves; the meta
	 primitives 118 primitiveDoPrimitiveWithArgs and 218 primitiveDoNamedPrimitiveWithArgs
	 run any primitive, e.g. a plugin primitive (Context>>tryNamedPrimitiveIn:for:withArgs:
	 in the debugger)"

	{ Spur64BitCoMemoryManager -> #X64. Spur32BitCoMemoryManager -> #IA32 } do: [ :each |
		| table |
		table := self primitiveTableFor: each key isa: each value.
		#( 117 118 120 218 ) do: [ :index |
			self
				assert: (table at: index) primMayCallBack
				description: each key name , ': primitive ' , index printString , ' must be marked #maycallback' ] ]
]
