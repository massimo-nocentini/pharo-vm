"
I check that a simulation stub does not remove the translation of a SmartSyntax primitive whose C name is the stub's selector, whatever the order in which the code generator adds the two methods.

MIDIPlugin>>#primitiveMIDIParameterGet: is translated as primitiveMIDIParameterGet, the selector of its <doNotGenerate> simulation stub; primitiveMIDIParameterGetOrSet calls it.  CCodeGenerator>>#addClass: adds the methods in the order of the class's selectors (identity hashes, different from one image build to the next), and a stub added after the primitive removed it: the C then called a function that it neither declared nor defined.
"
Class {
	#name : 'VMPluginSimulationStubTranslationTest',
	#superclass : 'TestCase',
	#category : 'VMMakerTests-Plugins',
	#package : 'VMMakerTests',
	#tag : 'Plugins'
}

{ #category : 'helpers' }
VMPluginSimulationStubTranslationTest >> codeGeneratorAddingMIDIPluginSelectors: selectors [

	| cg |
	MIDIPlugin initialize.
	cg := MIDIPlugin codeGeneratorClass new initialize.
	cg pluginClass: MIDIPlugin.
	cg vmMaker: VMMaker new.
	cg vmMaker vmmakerConfiguration: VMMakerConfiguration.
	selectors do: [ :each | cg addMethodFor: MIDIPlugin selector: each ].
	^ cg
]

{ #category : 'helpers' }
VMPluginSimulationStubTranslationTest >> parameterSelectors [

	^ #( #primitiveMIDIParameterGet: #primitiveMIDIParameterGet #primitiveMIDIParameterSet:value: #primitiveMIDIParameterSet )
]

{ #category : 'helpers' }
VMPluginSimulationStubTranslationTest >> assertTranslatesThePrimitivesIn: cg [

	self
		assert: ((cg methodNamed: #primitiveMIDIParameterGet) ifNotNil: [ :m | m smalltalkSelector ])
		equals: #primitiveMIDIParameterGet:.
	self
		assert: ((cg methodNamed: #primitiveMIDIParameterSet) ifNotNil: [ :m | m smalltalkSelector ])
		equals: #primitiveMIDIParameterSet:value:
]

{ #category : 'tests' }
VMPluginSimulationStubTranslationTest >> testPrimitivesAddedAfterTheirStubsAreTranslated [

	self assertTranslatesThePrimitivesIn:
		(self codeGeneratorAddingMIDIPluginSelectors: self parameterSelectors reversed)
]

{ #category : 'tests' }
VMPluginSimulationStubTranslationTest >> testPrimitivesAddedBeforeTheirStubsAreTranslated [

	self assertTranslatesThePrimitivesIn:
		(self codeGeneratorAddingMIDIPluginSelectors: self parameterSelectors)
]
